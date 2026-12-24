#if defined(NDEBUG)
#error "Column tests require assertions"
#endif

#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/html_pagination.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;
using Fill = ColumnFill;
using Side = FragmentationPageSide;
using Grid = std::vector<std::vector<std::string>>;
constexpr float measure = 224, extent = 80, gap = 16, epsilon = .001f;
constexpr auto revision = "field-jp-columns-v1";

struct Cancel {};
struct Host final : Platform {
    std::uint32_t id = 0;
    bool cancel = false;
    void check_cancelled() const override { if (cancel) throw Cancel{}; }
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string&, std::uint32_t) override { return 0; }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {}; }
};

template<class Exception, class Fn> void throws(Fn fn) {
    try { fn(); }
    catch (const Exception&) { return; }
    assert(false);
}

std::string lines(const std::string& letters) {
    std::string result;
    for (char c : letters) {
        if (!result.empty()) result += "<br/>";
        result += c;
    }
    return result;
}

std::string joined(const Grid& grid) {
    std::string text;
    for (const auto& page : grid) for (const auto& cell : page) text += cell;
    return text;
}

// Four 20px lines fit along the block axis. The inline measure is a multiple
// of both two and three columns after removing the intervening gutters.
struct Chapter {
    const FontResolver& fonts;
    ParagraphStrategy strategy;
    WritingMode mode = WritingMode::HorizontalTb;
    bool reverse = false;
    std::string root{};
    std::string css = "column-count:2;column-gap:16px;column-fill:auto";
    std::optional<ColumnOptions> override_columns{};
    float block_extent = extent;

    bool vertical() const { return mode != WritingMode::HorizontalTb; }
    float width() const { return vertical() ? block_extent : measure; }
    float height() const { return vertical() ? measure : block_extent; }

    PageCursor open(const std::string& body, Host& host, PageOptions options = {}) const {
        const std::string writing = !vertical() ? "horizontal-tb" :
            mode == WritingMode::VerticalRl ? "vertical-rl" : "vertical-lr";
        const auto source = "<html lang='ja'><style>html{writing-mode:" + writing + ";" + root + "}"
            "html,body,p,h1,h2,div{font:16px/20px serif;padding:0;margin:0;orphans:1;widows:1}"
            "body{direction:" + (reverse ? "rtl" : "ltr") + ";" + css + "}</style>"
            "<body>" + body + "</body></html>";
        options.paragraph = strategy;
        options.columns = override_columns;
        return PageCursor(source, "columns.xhtml", width(), height(), host, fonts, options);
    }

    // Derive the logical column strictly from physical geometry. Both the
    // text and every independently computed selection must avoid the gap.
    std::size_t column(const Box& b, const ColumnLayout& layout) const {
        const auto sheet = std::floor(b.y / height());
        const float start = vertical() ? b.y - sheet * height() : b.x;
        const float end = start + (vertical() ? b.height : b.width);
        const float stride = layout.width + layout.gap;
        assert(start >= -epsilon && end > start && end <= measure + epsilon);
        const auto index = static_cast<std::size_t>((start + epsilon) / stride);
        assert(index < layout.count && end <= index * stride + layout.width + epsilon);
        return reverse ? layout.count - 1 - index : index;
    }

    void highlight(const Scene& scene, const ColumnLayout& layout, const TextGeometry& item) const {
        assert(item.column_fragment && item.column_fragment <= scene.column_fragments.size());
        const auto& f = scene.column_fragments[item.column_fragment - 1];
        const auto& b = item.bounds;
        assert(f.vertical == vertical() && item.vertical == f.vertical);
        assert(f.page == std::floor(b.y / height()) && f.column == column(b, layout));
        assert(b.x + epsilon >= f.bounds.x && b.y + epsilon >= f.bounds.y);
        assert(b.x + b.width <= f.bounds.x + f.bounds.width + epsilon &&
               b.y + b.height <= f.bounds.y + f.bounds.height + epsilon);
    }

    Grid inspect(const Scene& scene, const ColumnLayout& layout) const {
        const auto pages = static_cast<std::size_t>(scene.height / height());
        assert(scene.warnings.empty() && scene.width == width() && scene.height == height() * pages);
        assert(pages && scene.fragmentation_breaks.size() == pages + 1);
        for (std::size_t i = 0; i <= pages; ++i) {
            const auto& edge = scene.fragmentation_breaks[i];
            assert(edge.y == height() * i);
            if (i && i < pages) assert(edge.rule == FragmentationRule::Force);
            if (i == pages) assert(edge.rule == FragmentationRule::Allow && edge.page_side == Side::Any);
        }
        const SceneTextIndex index(scene);
        Grid grid(pages, std::vector<std::string>(layout.count));
        std::map<std::uint32_t, std::string> by_node;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text) continue;
            const auto& b = c.box;
            const auto p = static_cast<std::size_t>(b.y / height());
            assert(p < pages && b.x >= 0 && b.y >= 0 && b.width > 0 && b.height > 0);
            assert(b.x + b.width <= width() + epsilon && b.y + b.height <= (p + 1) * height() + epsilon);
            assert(c.text_node && c.shaped_text && !c.shaped_text->runs.empty());
            const auto hit = index.hit_test(b.x + b.width / 2, b.y + b.height / 2, 0);
            assert(hit && hit->anchor.node == c.text_node && hit->column_fragment);
            const auto& owner = scene.column_fragments.at(hit->column_fragment - 1);
            assert(owner.page == p && owner.column == column(b, layout));
            auto& source = by_node[c.text_node];
            assert(c.source_begin == source.size() && c.source_end == source.size() + c.text.size());
            source += c.text;
            grid[p][column(b, layout)] += c.text;
        }
        assert(!by_node.empty());
        const TextAnchor first{by_node.begin()->first, 0};
        const TextAnchor last{by_node.rbegin()->first, static_cast<std::uint32_t>(by_node.rbegin()->second.size())};
        const auto text = joined(grid);
        assert(index.selected_text(first, last) == text && index.selected_text(last, first) == text);
        // Touching vertical sheets still belong to independent fragments.
        const auto whole = index.selection_geometry(first, last);
        for (const auto& item : whole) highlight(scene, layout, item);
        std::size_t total = 0;
        for (std::size_t p = 0; p < pages; ++p) {
            const auto selection = index.selection_geometry(first, last, p * height(), (p + 1) * height());
            assert(!selection.empty());
            total += selection.size();
            for (const auto& item : selection) highlight(scene, layout, item);
        }
        assert(total == whole.size());
        return grid;
    }

    // During balancing speculative columns may be rolled back. Every exposed
    // checkpoint must represent an entire confirmed page, with no later edits.
    Scene verify(const std::string& body, const Grid& expected, Fill fill = Fill::Auto,
                 float gutter = gap) const {
        Host host;
        auto cursor = open(body, host);
        const auto layout = cursor.columns();
        const auto count = expected.front().size();
        assert(cursor.writing_mode() == mode && layout.reverse == reverse && layout.count == count);
        assert(layout.fill == fill && layout.gap == gutter);
        assert(std::abs(layout.width * count + gutter * (count - 1) - measure) < epsilon);
        struct Prefix { Scene scene; std::vector<std::uint8_t> checkpoint; };
        std::vector<Prefix> saved;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= expected.size());
            assert(cursor.scene().height == height() * cursor.pages_emitted());
            if (!cursor.done()) saved.push_back({cursor.scene(), cursor.checkpoint(revision)});
        }
        assert(cursor.done() && cursor.pages_emitted() == expected.size());
        const auto reference = serialize_scene(cursor.scene());
        auto cached = deserialize_scene(reference);
        assert(serialize_scene(cached) == reference);
        assert(inspect(cached, layout) == expected);
        for (std::size_t i = 0; i < saved.size(); ++i) {
            const auto& [prefix, bytes] = saved[i];
            auto earlier = cached;
            earlier.height = prefix.height;
            earlier.commands.resize(prefix.commands.size());
            earlier.anchors.resize(prefix.anchors.size());
            earlier.links.resize(prefix.links.size());
            earlier.column_fragments.resize(prefix.column_fragments.size());
            earlier.fragmentation_breaks.resize(prefix.fragmentation_breaks.size());
            assert(serialize_scene(earlier) == serialize_scene(prefix));

            Host fresh;
            auto resumed = open(body, fresh);
            throws<std::invalid_argument>([&] { resumed.restore(bytes, "other-font"); });
            resumed.restore(bytes, revision);
            assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == bytes);
            fresh.cancel = true;
            throws<Cancel>([&] { resumed.next(); });
            assert(resumed.checkpoint(revision) == bytes);
            fresh.cancel = false;
            assert(serialize_scene(resumed.finish()) == reference);
        }
        return cached;
    }
};

void distribution(Chapter c) {
    const std::string prose = "<p>" + lines("ABCDEFGHIJKLMN") + "</p>";
    c.verify(prose, {{"ABCD", "EFGH"}, {"IJKL", "MN"}});
    c.css += ";column-rule:2px solid #314159";
    const auto ruled = c.verify("<p>" + lines("ABCDEFGH") + "</p>", {{"ABCD", "EFGH"}});
    const float start = measure / 2 - 1;
    const Box divider = c.vertical() ? Box{0, start, extent, 2} : Box{start, 0, 2, extent};
    assert(std::count_if(ruled.commands.begin(), ruled.commands.end(), [&](const auto& cmd) {
        return cmd.kind == CommandKind::Fill && cmd.color == 0xff314159u && cmd.box == divider;
    }) == 1);
    c.css = "column-count:2;column-gap:16px;column-fill:balance";
    c.verify(prose, {{"ABCD", "EFGH"}, {"IJK", "LMN"}}, Fill::Balance);
    // Both the page sealed by the author and the chapter end are balanced.
    c.verify("<p style='break-after:page'>" + lines("ABCDEF") + "</p><p>" + lines("GHIJ") + "</p>",
             {{"ABC", "DEF"}, {"GH", "IJ"}}, Fill::Balance);

    const auto atomic = "<p>" + lines("ABCDE") + "</p><p style='break-inside:avoid'>" + lines("FGHI") + "</p>";
    c.verify(atomic, {{"ABCD", "E"}, {"FGHI", ""}}, Fill::Balance);
    c.css = "column-count:2;column-gap:16px;column-fill:balance-all";
    c.verify(atomic, {{"ABC", "DE"}, {"FGHI", ""}}, Fill::BalanceAll);
    c.verify("<p>" + lines("ABCDEF") + "</p>", {{"ABC", "DEF"}}, Fill::BalanceAll);

    // A common height alone can yield 3/3/1. A balanced seven-line
    // paragraph fits three columns with at most one line of difference.
    c.override_columns = ColumnOptions{.count = 3};
    Host host;
    auto cursor = c.open("<p>" + lines("ABCDEFG") + "</p>", host);
    const auto layout = cursor.columns();
    const auto grid = c.inspect(cursor.finish(), layout);
    assert(grid.size() == 1 && grid.front().size() == 3 && joined(grid) == "ABCDEFG");
    for (const auto& cell : grid.front()) assert(cell.size() == 2 || cell.size() == 3);
}

void openings(const Chapter& c) {
    // A heading and its opening paragraph can move to the next column,
    // or to the next page when the final column would strand the heading.
    c.verify("<p>" + lines("ABC") + "</p><h2>H</h2><p>X</p>", {{"ABC", "HX"}});
    c.verify("<p>" + lines("ABCDEFG") + "</p><h2>H</h2><p>X</p>",
             {{"ABCD", "EFG"}, {"HX", ""}});
    c.verify("<p>" + lines("AB") + "</p><h2>H</h2><p style='orphans:2'>" + lines("XYZ") + "</p>",
             {{"AB", "HXYZ"}});

    // A column break advances a single slot. A page request skips the
    // remainder, and a side request is resolved once per physical sheet.
    const auto scene = c.verify("<p style='break-before:left'>A</p>"
        "<p style='break-before:column'>B</p><p style='break-after:page'>C</p>"
        "<p style='break-after:column'>D</p><p style='break-after:column'>E</p>"
        "<p style='break-after:page'>F</p><p style='break-before:recto'>G</p>",
        {{"A", "BC"}, {"D", "E"}, {"F", ""}, {"G", ""}});
    assert(scene.fragmentation_breaks[0].page_side == Side::Left);
    assert(scene.fragmentation_breaks[1].page_side == Side::Any);
    assert(scene.fragmentation_breaks[2].page_side == Side::Any);
    assert(scene.fragmentation_breaks[3].page_side == Side::Recto);
    const auto pages = paginate_continuous_scene(scene, PaginationConfig{.viewport_height = c.height()});
    assert(pages.size() == 5 && pages.front().blank && !pages.back().blank);
}

void fractional_lines(Chapter c) {
    // Ten additions of a fractional line height need not produce the same
    // float as ten times that height. A feasible line must not be lost.
    c.block_extent = 370.75f;
    c.css = "column-count:3;column-gap:16px;column-fill:balance-all";
    const std::string text = "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDE";
    for (float leading : {19.6f, 23.3f}) {
        Host host;
        auto cursor = c.open("<p style='line-height:" + std::to_string(leading) + "px'>" +
                             lines(text) + "</p>", host);
        const auto layout = cursor.columns();
        const auto scene = cursor.finish();
        const auto grid = c.inspect(scene, layout);
        assert(grid.size() == 1 && scene.column_fragments.size() == 3 && joined(grid) == text);
        for (const auto& f : scene.column_fragments) {
            const auto n = grid.front().at(f.column).size();
            assert((n == 10 || n == 11) && std::abs(f.used - n * leading) < epsilon);
        }
    }
}

void sizing(Chapter c) {
    c.root = "column-width:58px;column-gap:16px;column-fill:balance";
    c.css.clear();
    const auto body = "<p>" + lines("ABCDEFGHI") + "</p>";
    c.verify(body, {{"ABC", "DEF", "GHI"}}, Fill::Balance);
    // Count is an upper bound when a minimum width is specified as well.
    c.css = "column-count:2;column-width:58px;column-gap:16px;column-fill:auto";
    c.verify(body, {{"ABCD", "EFGH"}, {"I", ""}});
    c.root.clear();
    c.css = "column-count:4;column-width:96px;column-gap:16px;column-fill:auto";
    c.verify(body, {{"ABCD", "EFGH"}, {"I", ""}});
    // A reader override replaces CSS count and width. Absent gap and fill
    // retain their author values. Explicit zero gap must be distinguishable.
    c.override_columns = ColumnOptions{.count = 3};
    c.verify(body, {{"ABCD", "EFGH", "I"}});
    c.override_columns = ColumnOptions{.count = 2, .gap = 0, .fill = Fill::Balance};
    c.verify(body, {{"ABCD", "EFGH"}, {"I", ""}}, Fill::Balance, 0);

    // A saved page prefix depends on the actual column geometry.
    Host host;
    auto cursor = c.open(body, host);
    assert(cursor.next() && !cursor.done());
    const auto saved = cursor.checkpoint(revision);
    c.override_columns->gap = 12;
    Host other;
    throws<std::invalid_argument>([&] { c.open(body, other).restore(saved, revision); });

    c.override_columns.reset();
    Host scrolling;
    PageOptions options;
    options.continuous = true;
    auto continuous = c.open(body, scrolling, options);
    assert(continuous.columns().count == 1);
    const auto scene = continuous.finish();
    assert(continuous.pages_emitted() == 1 && scene.height >= extent);
    assert(scene.fragmentation_breaks.size() > 2 && scene.column_fragments.empty());
}

void interactions(Chapter c) {
    // Exercise real wrapping, not just hard newlines. A quote spanning the
    // entire source must survive a different number of columns and pages.
    std::string text;
    for (unsigned i = 0; i < 18; ++i) text += "海辺の駅から";
    const auto body = "<p id='start'>" + text + "</p>";
    Host host;
    auto cursor = c.open(body, host);
    const auto layout = cursor.columns();
    const auto scene = cursor.finish();
    const auto grid = c.inspect(scene, layout);
    assert(grid.size() > 1 && !grid.front().back().empty() && joined(grid) == text);
    SceneTextIndex index(scene);
    const auto quotes = index.find_text(text);
    assert(quotes.size() == 1);
    const auto quote = index.capture_selector(quotes.front());
    assert(quote && quote->exact == text);
    c.override_columns = ColumnOptions{.count = 3};
    Host fresh;
    auto reflow = c.open(body, fresh);
    const auto other = reflow.columns();
    const auto cached = deserialize_scene(serialize_scene(reflow.finish()));
    assert(other.count == 3 && joined(c.inspect(cached, other)) == text);
    const SceneTextIndex changed(cached);
    const auto resolved = changed.resolve_selector(*quote);
    assert(resolved && changed.selected_text(resolved->range.start, resolved->range.end) == text);

    c.override_columns.reset();
    const auto linked = c.verify("<p>" + lines("ABCD") + "</p><p id='jump'><a href='#last'>E</a></p>"
        "<p>" + lines("FGH") + "</p><p id='last'>I</p>", {{"ABCD", "EFGH"}, {"I", ""}});
    const SceneInteractionIndex anchors(linked);
    const auto jump = anchors.element_anchor("jump"), last = anchors.element_anchor("last");
    assert(jump && last && c.column(jump->bounds, layout) == 1 && c.column(last->bounds, layout) == 0);
    assert(last->bounds.y >= c.height() && linked.links.size() == 1);
    const auto& b = linked.links.front().bounds;
    assert(c.column(b, layout) == 1);
    const auto target = anchors.hit_test_link(b.x + b.width / 2, b.y + b.height / 2);
    assert(target && target->href == "#last");
}

void repeated_trials(Chapter c) {
    c.css = "column-count:2;column-gap:16px;column-fill:balance-all";
    const auto body = "<p style='line-height:27px'>A</p><p>" + lines("BCDE") + "</p>";
    // Mixed leading requires probes between the average and peak heights.
    // Each paragraph needs at most a natural plan and the first trial plan.
    unsigned visits[2]{};
    PageOptions options;
    options.paragraph_ready = [&](std::size_t n, const ParagraphStats&) {
        assert(n < 2);
        ++visits[n];
    };
    Host host;
    auto cursor = c.open(body, host, options);
    const auto layout = cursor.columns();
    auto scene = cursor.finish();
    assert(visits[0] == 2 && visits[1] == 2);
    assert(joined(c.inspect(scene, layout)) == "ABCDE");
    assert(scene.column_fragments.size() == 2 && scene.column_fragments[0].used == 47 &&
           scene.column_fragments[1].used == 60);
}

void touching_columns(Chapter c) {
    // Seven full-width characters fill each 112px line exactly. With no
    // gutters or page margins, geometry alone cannot tell the lines apart.
    c.override_columns = ColumnOptions{.count = 2, .gap = 0, .fill = Fill::Auto};
    std::string cell;
    for (unsigned i = 0; i < 7 * 4; ++i) cell += "海";
    const Grid grid(3, {cell, cell});
    const auto text = joined(grid);
    const auto scene = c.verify("<p>" + text + "</p>", grid, Fill::Auto, 0);
    const auto hits = SceneTextIndex(scene).find_text(text);
    assert(hits.size() == 1);
    const auto& range = hits.front();
    const ColumnLayout layout{2, measure / 2, 0, Fill::Auto, c.reverse};
    const auto check = [&](const Scene& window, std::size_t first, std::size_t count) {
        assert(window.column_fragments.size() == count);
        const SceneTextIndex index(window);
        const auto selection = index.selection_geometry(range.start, range.end);
        assert(selection.size() == count * 4);
        const auto boxes = selection_boxes(window, range.start, range.end);
        assert(boxes.size() == selection.size());
        for (std::size_t i = 0; i < boxes.size(); ++i) assert(boxes[i] == selection[i].bounds);
        std::vector<unsigned> rows(count);
        for (const auto& item : selection) {
            c.highlight(window, layout, item);
            assert(item.vertical == c.vertical());
            assert((c.vertical() ? item.bounds.height : item.bounds.width) == layout.width);
            ++rows[item.column_fragment - 1];
        }
        std::size_t command = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& f = window.column_fragments[i];
            assert(f.page == (first + i) / 2 && f.column == (first + i) % 2);
            assert(f.bounds == scene.column_fragments.at(first + i).bounds && f.used == extent);
            assert(rows[i] == 4 && f.command_begin == command && f.command_end > command &&
                   f.command_end <= window.commands.size());
            // The shared UTF-8 boundary has a distinct trailing caret in
            // the previous track and leading caret in this one.
            const TextAnchor start{range.start.node, static_cast<std::uint32_t>((first + i) * cell.size())};
            const auto leading = index.caret_geometry(start);
            assert(leading && leading->column_fragment == i + 1);
            if (i) {
                const auto trailing = index.caret_geometry(start, true);
                assert(trailing && trailing->column_fragment == i);
            }
            std::string painted;
            for (; command < f.command_end; ++command) {
                const auto& cmd = window.commands[command];
                assert(cmd.kind == CommandKind::Text && c.column(cmd.box, layout) == f.column);
                painted += cmd.text;
            }
            assert(painted == cell);
        }
        assert(command == window.commands.size());
    };
    check(scene, 0, 6);
    for (std::size_t p = 0; p < grid.size(); ++p) {
        const float top = p * c.height(), end = top + c.height();
        const auto window = project_scene_window(scene, top, end);
        check(window, 2 * p, 2);
        check(deserialize_scene(serialize_scene(window)), 2 * p, 2);
        // A view of the lower vertical column renumbers it to fragment
        // one without changing the logical column or original page.
        if (c.vertical()) check(project_scene_window(scene, top + layout.width, end), 2 * p + 1, 1);
    }
}

void interrupted(Chapter c) {
    c.css = "column-count:2;column-gap:16px;column-fill:balance-all";
    const auto body = "<p>" + lines("ABCD") + "</p><p>" + lines("EF") + "</p>";
    Host host;
    PageOptions options;
    bool interrupt = true;
    options.paragraph_ready = [&](std::size_t ordinal, const ParagraphStats&) {
        if (interrupt && ordinal == 1) throw Cancel{};
    };
    auto cursor = c.open(body, host, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.pages_emitted() && cursor.scene().commands.empty() && cursor.scene().anchors.empty() &&
           cursor.scene().column_fragments.empty());
    interrupt = false;
    Host fresh;
    assert(serialize_scene(cursor.finish()) == serialize_scene(c.open(body, fresh).finish()));
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    assert(file);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const FontResolver fonts = [&](std::uint32_t) {
        return FontCascade{{face}, {GlyphFont{"FieldJP", 0, 400, false, {}}}};
    };
    for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        Chapter chapter{fonts, strategy};
        sizing(chapter);
        interrupted(chapter);
        for (auto mode : {WritingMode::HorizontalTb, WritingMode::VerticalRl, WritingMode::VerticalLr}) {
            chapter.mode = mode;
            distribution(chapter);
            fractional_lines(chapter);
            repeated_trials(chapter);
            openings(chapter);
            interactions(chapter);
            touching_columns(chapter);
        }
        chapter.mode = WritingMode::HorizontalTb;
        chapter.reverse = true;
        distribution(chapter);
        fractional_lines(chapter);
        openings(chapter);
        interactions(chapter);
        touching_columns(chapter);
    }
}
