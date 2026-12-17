#if defined(NDEBUG)
#error "Media overlay index tests require assertions"
#endif

#include "book/core/epub_fixed.h"
#include "book/core/epub_overlay_index.h"
#include "book/core/html_scene_cache.h"

#include <cassert>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {
using namespace bookcore::html;
using namespace bookcore::epub;

struct Host final : Platform {
    std::uint32_t next = 0;
    bool wants_reading_order() const override { return true; }
    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++next, .8f * size, .2f * size, .5f * size, .5f * size};
    }
    float measure(const std::string& s, std::uint32_t) override { return 8.f * s.size(); }
    std::string resolve(const std::string& path, const std::string&) override { return path; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0, 0, 32, 24}; }
};

OverlayCue cue(std::string path, std::string fragment = {}) {
    OverlayCue c;
    c.text = {std::move(path), std::move(fragment)};
    return c;
}

template<class E, class F>
bool rejects(F action) {
    try { action(); }
    catch (const E&) { return true; }
    return false;
}

void chapter() {
    const std::string path = "OPS/river#1.xhtml";
    const std::string other = "OPS/river.xhtml";
    const std::string source = R"(<html><body><section id="bank">
      <p id="line">Turn toward <span id="word%20id">π水</span> across the river and wait.</p>
      <p id="last" style="margin-top:180px">Done</p><span id="blank"></span>
      <p id="hidden" aria-hidden="true">Secret</p>
      </section></body></html>)";
    MediaOverlay book;
    book.cues = {cue(path, "word%20id"), cue(path, "bank"), cue(other, "line"),
                 cue(path, "line"), cue(path), cue(path, "word%20id"), cue(path, "last"),
                 cue(path, "hidden"), cue(path, "missing"), cue(path, "blank"), cue(other),
                 cue(path, "word id")};
    Host host;
    const auto wide = layout(source, path, 640, 640, host);
    const OverlayTextIndex index(book, path, wide);
    const ReadingIndex reading(wide);
    assert(index.node(4) == 1 && index.target_size(4) == wide.reading_order->nodes.size());
    assert(index.node(0) == reading.find_id("word%20id") && index.node(0) == index.node(5));
    assert(index.target_size(0) == 2 && index.target_size(1) > index.target_size(3));
    assert(index.target_size(9) == 1 && index.node(9));
    assert(index.ranges(9).empty() && index.highlights(9).empty());
    for (auto i : {2, 7, 8, 10, 11}) {
        assert(!index.node(i) && !index.target_size(i));
        assert(index.ranges(i).empty() && index.highlights(i).empty());
    }
    for (auto i : {0, 1, 3, 4, 5, 6}) {
        const auto n = index.node(i).value();
        assert(index.ranges(i) == reading.ranges(n));
        assert(index.highlights(i) == reading.highlights(n));
    }
    const auto word = index.ranges(0).at(0);
    assert(word.end.offset - word.start.offset == 5);
    MediaOverlay sparse;
    sparse.cues = {book.cues[0], book.cues[6]};
    const OverlayTextIndex selected(sparse, path, wide);
    assert(selected.ranges(0) == index.ranges(0) && selected.ranges(1) == index.ranges(6));
    assert(selected.cues_at(index.ranges(3).front().start).empty());
    const std::vector<std::size_t> active = {0, 1, 3, 4, 5};
    assert(index.cues_at(word.start) == active);
    assert(index.cues_at({word.start.node, word.start.offset + 2}) == active);
    assert(index.cues_at({word.start.node, word.start.offset + 1}).empty());
    assert(index.cues_at(word.end).empty() && index.cues_at({}).empty());
    assert((index.cues_at(index.ranges(3).front().start) == std::vector<std::size_t>{1, 3, 4}));
    assert((index.cues_at(index.ranges(6).front().start) == std::vector<std::size_t>{1, 4, 6}));
    assert(rejects<std::out_of_range>([&] { (void)index.node(book.cues.size()); }));
    assert(rejects<std::out_of_range>([&] { (void)index.ranges(book.cues.size()); }));
    assert(rejects<std::out_of_range>([&] { (void)index.highlights(book.cues.size()); }));
    assert(rejects<std::invalid_argument>([&] { OverlayTextIndex invalid(book, "", wide); }));
    Scene silent;
    assert(rejects<std::invalid_argument>([&] { OverlayTextIndex invalid(book, path, silent); }));

    // The same SMIL may point to another chapter with a colliding local ID.
    const auto next = layout("<p id='line'>Another chapter</p>", other, 320, 400, host);
    const OverlayTextIndex sibling(book, other, next);
    assert(sibling.node(2) && !sibling.node(3) && sibling.node(10) == 1);
    assert((sibling.cues_at(sibling.ranges(2).front().start) == std::vector<std::size_t>{2, 10}));

    // A new font size, a narrow column and a cache round-trip change the
    // paint boxes while preserving the cue's decoded-DOM positions.
    Host fresh;
    const auto narrow = deserialize_scene(serialize_scene(
        layout(source, path, 128, 640, fresh, "body { font-size:24px }")));
    const OverlayTextIndex reflow(book, path, narrow);
    assert(index.ranges(3) == reflow.ranges(3) && reflow.cues_at(word.start) == active);
    assert(reflow.highlights(3).size() > index.highlights(3).size());
    const auto first = project_scene_window(wide, 0, 100);
    const OverlayTextIndex window(book, path, first);
    book = {};  // The index borrows only its scene.
    assert(window.cues_at(word.start) == active && !window.highlights(0).empty());
    assert(window.ranges(6) == index.ranges(6) && window.highlights(6).empty());
    assert(!index.highlights(6).empty());
}

void artwork() {
    Host host;
    const auto page = layout_fixed_page(
        R"(<html xmlns="http://www.w3.org/1999/xhtml"><head>
         <meta name="viewport" content="width=240, height=320"/></head>
         <body><figure id="map"><img id="bay" src="map.png" alt="The bay"/></figure></body></html>)",
        "page.xhtml", "application/xhtml+xml", host);
    const auto svg = deserialize_scene(serialize_scene(layout_fixed_page(
        "<svg id='plate' viewBox='40 80 120 200'><title>West</title></svg>",
        "plate.svg", "image/svg+xml", host)));
    MediaOverlay book;
    book.cues = {cue("page.xhtml", "map"), cue("page.xhtml", "bay"), cue("plate.svg"),
                 cue("plate.svg", "plate"), cue("plate.svg", "plate")};
    const OverlayTextIndex left(book, "page.xhtml", page), right(book, "plate.svg", svg);
    assert(left.node(0) && left.node(1) && left.node(0) != left.node(1));
    assert(left.ranges(0).empty() && left.ranges(1).empty() && left.highlights(1).size() == 1);
    assert(left.highlights(0) == left.highlights(1) && !left.node(2));
    assert(right.node(2) == 1 && right.node(3) == right.node(4) && right.node(3) != 1);
    assert(!right.node(0) && right.cues_at({1, 0}).empty());
    for (auto i : {2, 3, 4}) {
        const auto boxes = right.highlights(i);
        assert(right.ranges(i).empty() && boxes.size() == 1);
        assert((boxes[0].bounds == Box{0, 0, 120, 200}));
    }
}

void svg_fragments() {
    Host host;
    const std::string source = R"svg(<svg xmlns="http://www.w3.org/2000/svg"
        id="chart" viewBox="40 -10 120 80">
        <title>The channel</title>
        <defs><rect id="model" x="50" y="0" width="20" height="20"/></defs>
        <g id="inlet" transform="translate(50 0)" aria-label="Inlet">
          <g transform="scale(2)">
            <rect id="pier" x="4" y="3" width="6" height="5"/>
          </g>
          <rect id="dock" x="40" y="25" width="12" height="8"/>
        </g>
        <rect id="cut" x="154" y="-6" width="20" height="13"/>
        <rect id="off" x="500" width="20" height="20"/>
        <g display="none"><rect id="none" x="60" width="20" height="20"/></g>
        <g aria-hidden="true"><rect id="secret" x="80" width="10" height="10"/></g>
    </svg>)svg";
    const auto page = layout_fixed_page(source, "river.svg", "image/svg+xml", host);
    const auto copy = deserialize_scene(serialize_scene(page));
    assert(copy.commands.size() == 1 && copy.svgs.size() == 1 && copy.svgs[0].source == source);
    MediaOverlay book;
    for (auto id : {"", "chart", "inlet", "pier", "dock", "cut", "off", "model", "none", "secret"})
        book.cues.push_back(cue("river.svg", id));
    const OverlayTextIndex index(book, "river.svg", copy);
    const ReadingIndex reading(copy);
    const auto speech = reading.sequence();
    assert(speech.size() == 1 && speech.front().text == "The channel");
    assert(reading.node(index.node(2).value()).label == "Inlet");
    assert(reading.node(index.node(3).value()).parent == index.node(2));
    assert(index.target_size(2) == 3 && copy.anchors.size() == 5);
    const auto check = [&](std::size_t i, Box expected) {
        const auto boxes = index.highlights(i);
        assert(index.node(i) && index.ranges(i).empty() && boxes.size() == 1);
        assert(boxes[0].bounds == expected);
    };
    check(0, {0, 0, 120, 80});
    check(1, {0, 0, 120, 80});
    check(2, {18, 16, 44, 27});
    check(3, {18, 16, 12, 10});
    check(4, {50, 35, 12, 8});
    check(5, {114, 4, 6, 13});
    for (auto i : {6, 7, 8, 9}) assert(!index.node(i) && index.highlights(i).empty());

    // The same viewBox letterboxed in a taller CSS viewport. The final
    // transform belongs to the layout viewport and is independent of DPI.
    const std::string_view ids[] = {"pier", "unknown"};
    const auto targets = bookcore::svg::element_bounds(source, {240, 240}, ids);
    assert(targets.size() == 2 && targets[0].x == 36 && targets[0].y == 72);
    assert(targets[0].width == 24 && targets[0].height == 20 && targets[1].width == 0);
    const auto outside = project_scene_window(copy, 100, 110);
    const OverlayTextIndex offscreen(book, "river.svg", outside);
    assert(offscreen.node(3) == index.node(3) && offscreen.highlights(3).empty());
}

void repeated_chapter() {
    // 50,000 cues each cover 4,096 text nodes. Materializing every pair
    // during construction would require over 200 million entries.
    Scene scene;
    auto order = std::make_shared<ReadingOrder>();
    order->nodes.emplace_back();
    for (std::uint32_t n = 1; n <= 4096; ++n) {
        scene.text_nodes.push_back({n, "A"});
        order->nodes.push_back({ReadingRole::Text, 1, 0, {}, {}, {}, {}, {{n, 0}, {n, 1}}});
    }
    scene.reading_order = order;
    MediaOverlay repeated;
    repeated.cues.assign(50000, cue("long.xhtml"));
    const OverlayTextIndex index(repeated, "long.xhtml", scene);
    assert(index.target_size(49999) == 4097 && index.ranges(0).size() == 4096);
    const auto all = index.cues_at({4096, 0});
    assert(all.size() == 50000);
    for (std::size_t i = 0; i < all.size(); ++i) assert(all[i] == i);
}
} // namespace

int main() {
    chapter();
    artwork();
    svg_fragments();
    repeated_chapter();
}
