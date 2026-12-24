#if defined(NDEBUG)
#error "Page side tests require assertions"
#endif
#include "book/core/html_pages.h"
#include "book/core/html_pagination.h"
#include "book/core/html_scene_cache.h"

#include <cassert>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using Side = FragmentationPageSide;
using Direction = PaginationConfig::Progression;
using First = PaginationConfig::PhysicalSide;
using Sheets = std::vector<std::string>;
constexpr auto revision = "field-jp-page-sides-v1";
constexpr float width = 192, height = 80;

struct Host final : Platform {
    std::uint32_t id = 0;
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

template<class Fn> void rejects(Fn fn) {
    try { fn(); }
    catch (const std::invalid_argument&) { return; }
    assert(false);
}

struct Slot {
    std::string text;
    Side side = Side::Any;
};

std::string ink(const Scene& scene, float top, float end) {
    std::string result;
    for (const auto& c : scene.commands) {
        if (c.kind != CommandKind::Text || c.box.y < top || c.box.y >= end) continue;
        assert(c.box.y + c.box.height <= end && c.text_node);
        result += c.text;
    }
    return result;
}

struct Chapter {
    const FontResolver& fonts;
    ParagraphStrategy strategy;
    std::string body;
    bool vertical = false;
    std::string body_style{};

    PageCursor open(Host& host, bool continuous = false) const {
        PageOptions options;
        options.paragraph = strategy;
        options.continuous = continuous;
        if (vertical) options.writing_mode = bookcore::WritingMode::VerticalRl;
        const auto html = "<html lang='ja'><style>"
            "body,p,h1,h2,table,tbody,tr,td{font:16px/20px serif;padding:0;margin:0;border:0;"
            "orphans:1;widows:1} table{width:100%;border-spacing:0}"
            "</style><body style='" + body_style + "'>" + body + "</body></html>";
        return PageCursor(html, "sides.xhtml", width, height, host, fonts, options);
    }

    // One cursor step adds a content slot, never a parity spacer. Store the
    // unresolved physical requirement at the *beginning* of the slot.
    Scene layout(const std::vector<Slot>& slots) const {
        Host host;
        auto cursor = open(host);
        std::vector<std::vector<std::uint8_t>> saved;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= slots.size());
            if (!cursor.done()) saved.push_back(cursor.checkpoint(revision));
        }
        assert(cursor.done() && cursor.pages_emitted() == slots.size());
        const auto full = serialize_scene(cursor.scene());
        const auto scene = deserialize_scene(full);
        assert(serialize_scene(scene) == full && scene.warnings.empty());
        assert(scene.height == slots.size() * height && scene.fragmentation_breaks.size() == slots.size() + 1);
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const auto& edge = scene.fragmentation_breaks[i];
            assert(edge.y == i * height && edge.page_side == slots[i].side);
            if (i || slots[i].side != Side::Any) assert(edge.rule == FragmentationRule::Force);
            assert(!slots[i].text.empty() && ink(scene, edge.y, edge.y + height) == slots[i].text);
        }
        const auto& end = scene.fragmentation_breaks.back();
        assert(end.y == scene.height && end.page_side == Side::Any && end.rule == FragmentationRule::Allow);
        for (std::size_t i = 0; i < saved.size(); ++i) {
            Host fresh;
            auto resumed = open(fresh);
            rejects([&] { resumed.restore(saved[i], "other-font"); });
            resumed.restore(saved[i], revision);
            assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == saved[i]);
            assert(serialize_scene(resumed.finish()) == full);
        }
        return scene;
    }

    void continuous(const std::string& text) const {
        Host host;
        auto cursor = open(host, true);
        const auto scene = cursor.finish();
        assert(cursor.pages_emitted() == 1 && scene.height == height);
        assert(ink(scene, 0, scene.height) == text);
        // Turning a scrolled chapter still stops at the author's breaks, but
        // there are no sheets to take a side of.
        assert(scene.fragmentation_breaks.size() >= 2);
        for (const auto& edge : scene.fragmentation_breaks) assert(edge.page_side == Side::Any);
    }
};

// Empty strings in an expected sheet sequence are physical blanks. A blank
// must consume neither source nor paint. Restart on both sides of every gap.
void sheets(const Scene& scene, const Sheets& expected, First first = First::Right,
            Direction direction = Direction::LeftToRight) {
    PaginationConfig config;
    config.viewport_height = height;
    config.first_page_side = first;
    config.progression = direction;
    const auto pages = paginate_continuous_scene(scene, config);
    assert(pages.size() == expected.size() && !pages.empty() && !pages.back().blank);
    const auto cached = deserialize_scene(serialize_scene(scene));
    PaginationCursor cursor(scene, config);
    auto other = config;
    other.progression = direction == Direction::LeftToRight ? Direction::RightToLeft : Direction::LeftToRight;
    rejects([&] { PaginationCursor(cached, other).restore(cursor.checkpoint()); });
    other = config;
    other.first_page_side = first == First::Right ? First::Left : First::Right;
    rejects([&] { PaginationCursor(cached, other).restore(cursor.checkpoint()); });
    std::size_t slot = 0;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const auto saved = cursor.checkpoint();
        PaginationCursor fresh(cached, config);
        fresh.restore(saved);
        assert(fresh.pages_emitted() == i && fresh.checkpoint() == saved);
        const auto slice = cursor.next();
        assert(slice && *slice == pages[i] && fresh.next() == slice);
        assert(!slice->forced && slice->source_top == slot * height);
        const auto paint = compose_page(scene, *slice, config);
        if (expected[i].empty()) {
            assert(slice->blank && !slice->required && slice->next_page_side == Side::Any);
            assert(slice->source_bottom == slice->source_top && paint.fragments.empty());
        } else {
            ++slot;
            assert(!slice->blank && slice->source_bottom == slot * height);
            assert(slice->required == (slice->source_bottom < scene.height));
            assert(slice->next_page_side == scene.fragmentation_breaks.at(slot).page_side);
            assert(ink(scene, slice->source_top, slice->source_bottom) == expected[i]);
            assert(paint.fragments.size() == 1 && paint.fragments.front().kind == PageFragmentKind::Body);
            const auto& f = paint.fragments.front();
            assert(f.source.y == slice->source_top && f.destination.y == 0 && f.source.height == height);
        }
    }
    assert(slot * height == scene.height && cursor.done() && !cursor.next());
}

void absolute_sides(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<p style='break-before:right;break-after:right'>A</p>"
        "<p style='break-before:auto;page-break-after:left'>B</p>"
        "<p>C</p><p style='page-break-before:left;break-after:right'>D</p>"};
    const auto scene = chapter.layout({{"A", Side::Right}, {"B", Side::Right},
                                       {"C", Side::Left}, {"D", Side::Left}});
    // Changing progression alone cannot flip a physical left/right request.
    for (auto direction : {Direction::LeftToRight, Direction::RightToLeft}) {
        sheets(scene, {"A", "", "B", "C", "", "D"}, First::Right, direction);
        sheets(scene, {"", "A", "", "B", "C", "", "D"}, First::Left, direction);
    }
    chapter.continuous("ABCD");
}

void relative_sides(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<p style='break-before:recto;break-after:right'>A</p>"
        "<p style='break-before:verso;break-after:left'>B</p>"
        "<p style='break-before:verso;break-after:recto'>C</p>"
        "<p style='break-before:auto;break-after:left'>D</p>"};
    const auto scene = chapter.layout({{"A", Side::Recto}, {"B", Side::Verso},
                                       {"C", Side::Verso}, {"D", Side::Recto}});
    // Reuse the identical Scene when switching the binding side. Recto is
    // the right side for LTR and the left side for RTL.
    const Sheets aligned{"A", "B", "", "C", "D"}, opposite{"", "A", "B", "", "C", "D"};
    sheets(scene, aligned, First::Right, Direction::LeftToRight);
    sheets(scene, opposite, First::Left, Direction::LeftToRight);
    sheets(scene, opposite, First::Right, Direction::RightToLeft);
    sheets(scene, aligned, First::Left, Direction::RightToLeft);
    chapter.continuous("ABCD");

    Chapter opening{fonts, strategy, "<p>Start</p>", false, "break-before:verso"};
    const auto first = opening.layout({{"Start", Side::Verso}});
    sheets(first, {"", "Start"});
    sheets(first, {"Start"}, First::Right, Direction::RightToLeft);
    opening.continuous("Start");

    // Vertical columns do not fix the binding direction. Logical side
    // requests must remain unresolved until the host chooses progression.
    Chapter vertical{fonts, strategy, "<p style='break-before:verso'>海</p>"
        "<p style='break-before:recto'>駅</p>", true};
    const auto columns = vertical.layout({{"海", Side::Verso}, {"駅", Side::Recto}});
    sheets(columns, {"", "海", "駅"}, First::Right, Direction::LeftToRight);
    sheets(columns, {"海", "駅"}, First::Right, Direction::RightToLeft);
}

void priorities(const FontResolver& fonts, ParagraphStrategy strategy) {
    // A later forced break-before overrides break-after. An ordinary
    // before:page clears the side; auto and avoid retain the earlier force.
    Chapter chapter{fonts, strategy, "<p style='break-after:right'>A</p>"
        "<p style='break-before:left;break-after:left'>B</p>"
        "<p style='break-before:page;break-after:left'>C</p>"
        "<p style='break-before:avoid'>D</p>"};
    const auto scene = chapter.layout({{"A"}, {"B", Side::Left}, {"C"}, {"D", Side::Left}});
    sheets(scene, {"A", "B", "C", "D"});
    sheets(scene, {"A", "", "B", "C", "D"}, First::Left);

    // No unrequested leading parity change or trailing sheet at end of book.
    Chapter terminal{fonts, strategy, "<p style='break-after:recto'>Only</p>"};
    const auto last = terminal.layout({{"Only"}});
    sheets(last, {"Only"});
    sheets(last, {"Only"}, First::Left);
}

void empty_targets(const FontResolver& fonts, ParagraphStrategy strategy) {
    // A zero-height link destination moves with the first visible row.
    Chapter start{fonts, strategy, "<div id='jump'></div><table>"
        "<tr style='break-before:left'><td>Row</td></tr></table>"};
    const auto first = start.layout({{"Row", Side::Left}});
    sheets(first, {"", "Row"});
    assert(first.anchors.size() == 1 && first.anchors.front().id == "jump" &&
           first.anchors.front().bounds.y == 0);

    // The heading's later forced request wins across the empty anchor.
    Chapter chapter{fonts, strategy, "<p style='break-after:right'>Intro</p>"
        "<div id='jump'></div><h2 style='break-before:left'>Next</h2><p>End</p>"};
    const auto scene = chapter.layout({{"Intro"}, {"NextEnd", Side::Left}});
    sheets(scene, {"Intro", "NextEnd"});
    sheets(scene, {"Intro", "", "NextEnd"}, First::Left);
    assert(scene.anchors.size() == 1 && scene.anchors.front().id == "jump" &&
           scene.anchors.front().bounds.y == height);

    Chapter separators{fonts, strategy, "<div></div><p style='break-before:left'>Start</p>"
        "<div style='break-before:right'></div><div></div><p>Middle</p>"
        "<div style='break-before:right'></div>"};
    sheets(separators.layout({{"Start", Side::Left}, {"Middle", Side::Right}}), {"", "Start", "Middle"});

    Chapter end{fonts, strategy, "<p style='break-after:left'>Last</p><div id='jump'></div>"};
    const auto last = end.layout({{"Last"}});
    sheets(last, {"Last"});
    assert(last.anchors.size() == 1 && last.anchors.front().id == "jump");
}

void continuations(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter long_text{fonts, strategy, "<p>Intro</p><p style='break-before:right;break-after:left'>"
        "A<br/>B<br/>C<br/>D<br/>E<br/>F<br/>G<br/>H<br/>I</p><p>Tail</p>"};
    const auto scene = long_text.layout({{"Intro"}, {"ABCD", Side::Right}, {"EFGH"}, {"I"}, {"Tail", Side::Left}});
    sheets(scene, {"Intro", "", "ABCD", "EFGH", "I", "Tail"});

    // Keep heading and opening line on the requested side. A separate
    // forced side on the following paragraph still outranks the default keep.
    Chapter title{fonts, strategy, "<p>Intro</p><h1 style='break-before:right'>H</h1>"
        "<p>Next</p><h2>I</h2><p style='break-before:right'>Last</p>"};
    const auto kept = title.layout({{"Intro"}, {"HNextI", Side::Right}, {"Last", Side::Right}});
    sheets(kept, {"Intro", "", "HNextI", "", "Last"});

    // Backtracking a stranded heading is an ordinary slot cut. Do not
    // propagate the previous side or the following paragraph's break-after.
    Chapter retreat{fonts, strategy, "<p style='break-before:left'>A<br/>B<br/>C</p>"
        "<h2>H</h2><p style='break-after:recto'>D</p><p>E</p>"};
    const auto moved = retreat.layout({{"ABC", Side::Left}, {"HD"}, {"E", Side::Recto}});
    sheets(moved, {"", "ABC", "HD", "", "E"});

    // An outstanding note occupies two further slots, including a partial
    // tail. Apply recto only once the actual heading begins.
    Chapter notes{fonts, strategy, "<p>Read<a role='doc-noteref' href='#n'>[1]</a></p>"
        "<aside id='n' role='doc-footnote'><p>A<br/>B<br/>C<br/>D<br/>E<br/>F<br/>G</p></aside>"
        "<h2 style='break-before:recto'>Next</h2><p>End</p>"};
    const auto deferred = notes.layout({{"Read[1]AB"}, {"CDE"}, {"FG"}, {"NextEnd", Side::Recto}});
    sheets(deferred, {"Read[1]AB", "CDE", "FG", "", "NextEnd"});
    sheets(deferred, {"Read[1]AB", "CDE", "FG", "NextEnd"}, First::Right, Direction::RightToLeft);
}

void table_rows(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter table{fonts, strategy, "<p>Intro</p><table><tbody><tr><td>A</td></tr>"
        "<tr style='break-after:left'><td>B</td></tr>"
        "<tr style='break-before:right;break-after:recto'><td>C</td></tr>"
        "<tr style='break-after:verso'><td>D</td></tr></tbody></table><p>Tail</p>"};
    const auto scene = table.layout({{"IntroAB"}, {"C", Side::Right}, {"D", Side::Recto}, {"Tail", Side::Verso}});
    sheets(scene, {"IntroAB", "", "C", "", "D", "Tail"});
    sheets(scene, {"IntroAB", "", "C", "D", "Tail"}, First::Right, Direction::RightToLeft);

    Chapter first{fonts, strategy, "<table><tbody><tr style='break-before:left'><td>Row</td></tr>"
        "<tr><td>Next</td></tr></tbody></table>"};
    sheets(first.layout({{"RowNext", Side::Left}}), {"", "RowNext"});
    first.continuous("RowNext");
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
        absolute_sides(fonts, strategy);
        relative_sides(fonts, strategy);
        priorities(fonts, strategy);
        empty_targets(fonts, strategy);
        continuations(fonts, strategy);
        table_rows(fonts, strategy);
    }
}
