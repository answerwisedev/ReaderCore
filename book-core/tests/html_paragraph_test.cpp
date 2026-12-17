#if defined(NDEBUG)
#error "Paragraph tests require assertions"
#endif
#include "../src/html_paragraph.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

using namespace bookcore::html;
using namespace bookcore::html::detail;

namespace {
LinePlan layout(const std::vector<ParagraphItem>& items, ParagraphStrategy strategy, float measure,
                bool justify = false) {
    return plan_lines(items, {measure, 0, justify, strategy}, {});
}

std::vector<std::size_t> breaks(const LinePlan& plan) {
    std::vector<std::size_t> ends;
    for (auto line : plan.lines) ends.push_back(line.next);
    return ends;
}

void test_contextual_advances() {
    const ParagraphItem full{10, true};
    auto reduced = full;
    reduced.join_before = 5;
    for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        assert(layout({full, full, reduced}, strategy, 25).lines.size() == 1);
        assert(layout({full, full, reduced}, strategy, 24).lines.size() == 2);
        // A break between the pair must restore both sides, regardless
        // of whether the first or the second glyph was condensed.
        assert((breaks(layout({full, full, reduced, full}, strategy, 15)) ==
                std::vector<std::size_t>{1, 3, 4}));
        assert((breaks(layout({full, reduced, full}, strategy, 14)) ==
                std::vector<std::size_t>{1, 2, 3}));
        assert(layout({full, reduced, reduced}, strategy, 20).lines.size() == 1);
    }
    for (auto invalid : {-1.0, 11.0, std::numeric_limits<double>::quiet_NaN()}) {
        reduced.join_before = invalid;
        try { layout({full, reduced}, ParagraphStrategy::Greedy, 20); assert(false); }
        catch (const std::invalid_argument&) {}
    }
}

void test_discretionaries() {
    // The unbroken word is 28 units. The line breaks use measured fragments,
    // including a different internal width across a pair of cuts.
    ParagraphItem word{28};
    word.cuts = {{3, 8, 20, 1, {}}, {7, 19, 9, 1, {10}}};
    for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        const auto narrow = layout({word}, strategy, 10);
        assert(narrow.lines.size() == 3 && narrow.stats.hyphens == 2);
        assert(narrow.lines[0].byte == 3 && narrow.lines[1].byte == 7);
        assert(narrow.lines.back().next == 1 && !narrow.lines.back().mark);
        const auto wide = layout({word}, strategy, 28);
        assert(wide.lines.size() == 1 && !wide.stats.hyphens);
        const auto forced = layout({{8}, {0, true, false, true}, word}, strategy, 60);
        assert((breaks(forced) == std::vector<std::size_t>{2, 3}));
    }
}

void test_hyphen_runs() {
    // When legal fragments of a long compound are the only way to make
    // progress, the soft run penalty must never turn into a prohibition.
    ParagraphItem compound{25};
    for (std::uint32_t pos = 5; pos < 25; pos += 5) {
        Discretionary cut{pos, float(pos), float(25 - pos), 1, {}};
        for (const auto& prior : compound.cuts)
            cut.internal.push_back(float(pos - prior.byte + 1));
        compound.cuts.push_back(cut);
    }
    const auto opt = ParagraphStrategy::Optimized;
    const auto narrow = layout({compound}, opt, 6, true);
    assert(narrow.stats.fallback == ParagraphFallback::None && narrow.stats.hyphens == 4);
    assert(narrow.lines.size() == 5 && !narrow.lines.back().mark);
    for (std::size_t i = 0; i < 4; ++i)
        assert(narrow.lines[i].mark && narrow.lines[i].byte == (i + 1) * 5);

    // Scaling the type and measure together also scales every discretionary
    // fragment, including inner pieces reached after earlier marked lines.
    std::vector<ParagraphItem> mixed = {{10}, {3, true, true}, compound, {3, true, true},
                                        compound, {3, true, true}, {8}};
    const auto small = layout(mixed, opt, 17, true);
    for (auto& item : mixed) {
        item.width *= 2;
        for (auto& cut : item.cuts) {
            cut.prefix *= 2;
            cut.suffix *= 2;
            cut.mark *= 2;
            for (auto& part : cut.internal) part *= 2;
        }
    }
    const auto large = layout(mixed, opt, 34, true);
    assert(small.stats.hyphens && small.stats.fallback == ParagraphFallback::None);
    assert(breaks(small) == breaks(large));
    for (std::size_t i = 0; i < small.lines.size(); ++i)
        assert(small.lines[i].byte == large.lines[i].byte &&
               small.lines[i].mark == large.lines[i].mark);
}

void test_spacing() {
    // A small reduction of the first space fits a second word on the first
    // line. No reduction is permitted on an unjustified or final line.
    const std::vector<ParagraphItem> items = {{8}, {5, true, true}, {8}, {5, true, true}, {12}};
    const auto greedy = layout(items, ParagraphStrategy::Greedy, 20, true);
    assert((breaks(greedy) == std::vector<std::size_t>{2, 4, 5}));
    const auto opt = ParagraphStrategy::Optimized;
    assert((breaks(layout(items, opt, 20, true)) == std::vector<std::size_t>{4, 5}));
    assert(breaks(layout(items, opt, 19.5f, true)) == breaks(greedy));
    assert(breaks(layout(items, opt, 20, false)) == breaks(greedy));
    assert(layout({{8}, {5, true, true}, {8}}, opt, 20, true).lines.size() == 2);
    // One physical line ends with br and a second br forces a blank line.
    const std::vector<ParagraphItem> forced = {
        {8}, {0, true, false, true}, {0, true, false, true}, {2}};
    assert((breaks(layout(forced, opt, 60)) == std::vector<std::size_t>{2, 3, 4}));
}

void test_frozen_suffix() {
    for (const auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        const std::vector<ParagraphItem> cells(10, ParagraphItem{4, true});
        const auto original = plan_lines(cells, {20, 8, false, strategy}, {});
        assert(original.lines.front().next == 3);
        // A new float narrows the second row only. The paragraph indent
        // already occurred, and the confirmed row must not be optimized again.
        const float widths[] = {8};
        const auto first = std::span(original.lines).first(1);
        const auto revised = plan_lines(cells, {20, 8, false, strategy, widths, first}, {});
        assert((breaks(revised) == std::vector<std::size_t>{3, 5, 10}));
        assert(revised.stats.lines == 3 && revised.stats.hyphens == 0);
        assert(revised.stats.fallback == ParagraphFallback::None);

        // Width can recover inside the same word, or a second float can
        // force a second cut at a byte offset relative to the original word.
        ParagraphItem word{28};
        word.cuts = {{3, 8, 20, 1, {}}, {7, 19, 9, 1, {10}}};
        const float narrow[] = {9, 10};
        const auto split = plan_lines({&word, 1}, {28, 0, false, strategy, narrow}, {});
        const auto prefix = std::span(split.lines).first(1);
        const auto wide = plan_lines({&word, 1}, {28, 23, false, strategy, {}, prefix}, {});
        assert((wide.lines == std::vector<LineEnd>{{0, 3, true}, {1}}));
        assert(wide.stats.lines == 2 && wide.stats.hyphens == 1);
        const auto again = plan_lines({&word, 1}, {28, 0, false, strategy, {narrow + 1, 1}, prefix}, {});
        assert(again.lines == split.lines && again.stats.hyphens == 2);
        assert((again.lines == std::vector<LineEnd>{{0, 3, true}, {0, 7, true}, {1}}));
        const auto twice = std::span(again.lines).first(2);
        assert(plan_lines({&word, 1}, {28, 0, false, strategy, {}, twice}, {}).lines == again.lines);

        // Both a hard break and a blank line consume an original item.
        const std::vector<ParagraphItem> forced = {{8}, {0, true, false, true},
            {0, true, false, true}, {3, true}, {3, true}, {9}};
        const LineEnd confirmed[] = {{2}, {3}};
        const float last[] = {6};
        const auto hard = plan_lines(forced, {16, 7, false, strategy, last, confirmed}, {});
        assert((breaks(hard) == std::vector<std::size_t>{2, 3, 5, 6}));
    }
}

void test_frozen_hyphen_history() {
    // A third consecutive hyphen is costlier than ending on the separator.
    // Losing the history of the two frozen lines would pick a third cut.
    ParagraphItem word{15};
    word.cuts = {{5, 5, 10, 1, {}}, {10, 10, 5, 1, {6}}};
    const std::vector<ParagraphItem> items = {word, {2, true, true}, word};
    const auto opt = ParagraphStrategy::Optimized;
    for (const float measure : {13.f, 20.f}) {
        const float widths[] = {6, 6, 13};
        const auto full = plan_lines(items, {measure, 0, false, opt, widths}, {});
        assert(full.stats.fallback == ParagraphFallback::None);
        std::vector<LineEnd> expected = {{0, 5, true}, {0, 10, true}, {2}};
        if (measure == 13) expected.push_back({2, 10, true});
        expected.push_back({3});
        assert(full.lines == expected);
        for (std::size_t n = 1; n < full.lines.size(); ++n) {
            const auto remaining = std::span(widths).subspan(std::min(n, std::size(widths)));
            const auto frozen = std::span(full.lines).first(n);
            const auto replay = plan_lines(items, {measure, 0, false, opt, remaining, frozen}, {});
            assert(replay.lines == full.lines && replay.stats.hyphens == full.stats.hyphens);
        }
    }
}

void test_invalid_frozen() {
    ParagraphItem word{28};
    word.cuts = {{3, 8, 20, 1, {}}, {7, 19, 9, 1, {}}};
    const std::vector<ParagraphItem> items = {word, {0, true, false, true}, {2, true}, {3}};
    const auto reject = [&](std::vector<LineEnd> prefix) {
        try { (void)plan_lines(items, {30, 0, false, ParagraphStrategy::Greedy, {}, prefix}, {}); }
        catch (const std::invalid_argument&) { return; }
        assert(false);
    };
    reject({{0}});
    reject({{0, 4, true}});                 // Not a legal byte.
    reject({{0, 3, false}});                // Missing synthetic mark.
    reject({{0, 3, true}, {0, 7, true}});   // No measured internal fragment.
    reject({{0, 7, true}, {0, 3, true}});
    reject({{1}});                          // Must consume the br too.
    reject({{2}, {2}});
    reject({{3}});                          // Skips the mandatory br.
    reject({{2}, {4}});                     // No remaining suffix.
    reject({{2}, {5}});
}

void test_variable_measures() {
    const auto opt = ParagraphStrategy::Optimized;
    const auto greedy = ParagraphStrategy::Greedy;

    // The cheapest path to item 2 fills row 0 but strands item 3 in a
    // five-unit gap. A second path reaches the same item one row later.
    const std::vector<ParagraphItem> stepped = {{6, true}, {4, true}, {9, true}, {6}};
    const float narrow_second[] = {10, 5};
    const auto best = plan_lines(stepped, {16, 0, false, opt, narrow_second}, {});
    assert(best.stats.fallback == ParagraphFallback::None);
    assert((breaks(best) == std::vector<std::size_t>{1, 2, 4}));
    const auto local = plan_lines(stepped, {16, 0, false, greedy, narrow_second}, {});
    assert((breaks(local) == std::vector<std::size_t>{2, 3, 4}));

    for (auto strategy : {greedy, opt}) {
        const std::vector<ParagraphItem> cells(9, ParagraphItem{4, true});
        const float widths[] = {12, 8};
        const auto indented = plan_lines(cells, {20, 4, false, strategy, widths}, {});
        assert(indented.stats.fallback == ParagraphFallback::None);
        assert((breaks(indented) == std::vector<std::size_t>{2, 4, 9}));

        // A paragraph may end before its last supplied measure. A forced
        // blank line still advances the row, even with zero available width.
        const float early[] = {36, 1, 2};
        const auto short_text = plan_lines(cells, {40, 0, false, strategy, early}, {});
        assert(short_text.stats.fallback == ParagraphFallback::None);
        assert((breaks(short_text) == std::vector<std::size_t>{9}));
        const std::vector<ParagraphItem> forced = {{4}, {0, true, false, true},
            {0, true, false, true}, {5, true}, {5, true}, {5}};
        const float forced_widths[] = {4, 0, 5};
        const auto blank = plan_lines(forced, {10, 0, false, strategy, forced_widths}, {});
        assert(blank.stats.fallback == ParagraphFallback::None);
        assert((breaks(blank) == std::vector<std::size_t>{2, 3, 4, 6}));

        // Width recovery may occur while inside a discretionary word.
        ParagraphItem word{28};
        word.cuts = {{3, 8, 20, 1, {}}, {7, 19, 9, 1, {10}}};
        const float cuts[] = {9, 10};
        const auto split = plan_lines({&word, 1}, {20, 0, false, strategy, cuts}, {});
        assert(split.stats.fallback == ParagraphFallback::None);
        assert(split.stats.hyphens == 2 && split.lines.size() == 3);
        assert(split.lines[0].byte == 3 && split.lines[1].byte == 7 && split.lines[2].next == 1);

        // No cut fits the first row. Return the intact atom so the compositor
        // can move below the float, without losing the rest of the paragraph.
        const float blocked[] = {0, 6};
        const auto stalled = plan_lines(stepped, {16, 0, false, strategy, blocked}, {});
        assert(stalled.stats.fallback == (strategy == opt ? ParagraphFallback::NoPath :
                                                          ParagraphFallback::None));
        assert((breaks(stalled) == std::vector<std::size_t>{1, 2, 4}));
    }
    for (float invalid : {-1.f, std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::quiet_NaN()}) {
        bool rejected = false;
        try { (void)plan_lines(stepped, {16, 0, false, opt, {&invalid, 1}}, {}); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
    }
}

void test_variable_work_bounds() {
    const auto opt = ParagraphStrategy::Optimized;
    const auto greedy = ParagraphStrategy::Greedy;
    const std::vector<ParagraphItem> items(1000, ParagraphItem{1, true});
    // Returning to full width must coalesce histories, even when the caller
    // supplied a long list of redundant full-width rows.
    std::vector<float> widths(1000, 4);
    widths[0] = 2;
    widths[1] = 3;
    const auto result = plan_lines(items, {4, 0, false, opt, widths}, {});
    assert(result.stats.fallback == ParagraphFallback::None);
    assert(result.stats.candidates <= 6 * items.size());
    assert(result.lines.front().next == 2 && result.lines[1].next == 5);
    assert(result.lines.back().next == items.size());

    // A long varying prefix can exhaust the work budget even when each row
    // is narrow. Restart greedy at row zero with precisely the same measures.
    for (std::size_t i = 0; i < widths.size(); ++i) widths[i] = i % 2 ? 3 : 2;
    const auto capped = plan_lines(items, {4, 0, false, opt, widths}, {});
    const auto local = plan_lines(items, {4, 0, false, greedy, widths}, {});
    assert(capped.stats.fallback == ParagraphFallback::CandidateLimit);
    assert(capped.stats.candidates == 65536 + local.stats.candidates);
    assert(breaks(capped) == breaks(local) && capped.lines.back().next == items.size());
    // Conversely, a single reachable point per row costs linear work.
    std::fill(widths.begin(), widths.end(), 1);
    const auto narrow = plan_lines(items, {4, 0, false, opt, widths}, {});
    assert(narrow.stats.fallback == ParagraphFallback::None && narrow.lines.size() == items.size());
    assert(narrow.stats.candidates <= 2 * items.size());

    // Only the suffix contributes to the optimizer's work limits. A long
    // confirmed prefix cannot exhaust its budget or suppress cancellation.
    const std::vector<ParagraphItem> long_text(5000, ParagraphItem{1, true});
    std::vector<LineEnd> frozen;
    for (std::size_t i = 4; i <= 4996; i += 4) frozen.push_back({i});
    const auto resumed = plan_lines(long_text, {4, 0, false, opt, {}, frozen}, {});
    assert(resumed.stats.fallback == ParagraphFallback::None && resumed.stats.candidates <= 10);
    assert(resumed.stats.lines == 1250 && resumed.lines.back().next == long_text.size());
    assert(std::equal(frozen.begin(), frozen.end(), resumed.lines.begin()));
    unsigned checks = 0;
    try {
        (void)plan_lines(long_text, {4, 0, false, opt, {}, frozen}, [&] { if (++checks == 2) throw 42; });
        assert(false);
    } catch (int code) { assert(code == 42); }
}

void test_cost_bounds() {
    auto strategy = ParagraphStrategy::Optimized;
    for (auto count : {1000, 5000}) {
        std::vector<ParagraphItem> many(count, ParagraphItem{1, true});
        const auto planned = layout(many, strategy, 400);
        assert(planned.stats.fallback == (count == 1000 ? ParagraphFallback::CandidateLimit :
                                                          ParagraphFallback::BreakpointLimit));
        assert(breaks(planned) == breaks(layout(many, ParagraphStrategy::Greedy, 400)));
        assert(planned.stats.candidates <= 65536 + 2 * many.size());
        bool cancelled = false;
        try { (void)plan_lines(many, {400, 0, true, strategy}, [] { throw 42; }); }
        catch (int) { cancelled = true; }
        assert(cancelled);
    }
    bool rejected = false;
    try { (void)layout({{std::numeric_limits<float>::quiet_NaN()}}, strategy, 10); }
    catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
}

void test_scale_and_coverage() {
    std::mt19937 rng(0x23127);
    for (int repeat = 0; repeat < 200; ++repeat) {
        std::vector<ParagraphItem> items;
        for (unsigned n = 1 + rng() % 50; n; --n) {
            if (!items.empty()) items.push_back({float(2 + rng() % 4), true, true});
            items.push_back({float(6 + rng() % 18)});
        }
        for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
            const auto plan = layout(items, strategy, 65, true);
            assert(plan.stats.fallback == ParagraphFallback::None);
            std::size_t first = 0;
            for (auto line : plan.lines) {
                assert(line.next > first && line.next <= items.size());
                double width = 0, space = 0;
                for (auto i = first; i < line.next; ++i) {
                    if (items[i].space && i + 1 == line.next) continue;
                    width += items[i].width;
                    if (items[i].space) space += items[i].width;
                }
                assert(width - max_space_shrink * space <= 65);
                first = line.next;
            }
            assert(first == items.size());
            auto scaled = items;
            for (auto& item : scaled) item.width *= 2;
            assert(breaks(layout(scaled, strategy, 130, true)) == breaks(plan));
        }
    }
}
}

int main() {
    test_contextual_advances();
    test_discretionaries();
    test_hyphen_runs();
    test_spacing();
    test_frozen_suffix();
    test_frozen_hyphen_history();
    test_invalid_frozen();
    test_variable_measures();
    test_variable_work_bounds();
    test_cost_bounds();
    test_scale_and_coverage();
}
