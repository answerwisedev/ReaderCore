// Sides named by the text flow, lists from right to left, and what a float or
// a table cell may hold.
#if defined(NDEBUG)
#undef NDEBUG
#endif

#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"
#include "book/core/layout_diagnostics.h"
#include "book/core/text_engine.h"
#include "scene_words.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;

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
    // Background tiles: "tile.png" is 40 x 20; every other image is unknown.
    Box image_size(const std::string& path) override {
        return path == "tile.png" ? Box{0, 0, 40, 20} : path == "dot.png" ? Box{0, 0, 8, 8} : Box{};
    }
};

struct Fixture {
    FontResolver fonts;
    static std::string source(const std::string& body, const std::string& css) {
        return "<!DOCTYPE html><html xmlns='http://www.w3.org/1999/xhtml'><head><style>"
            "body,p{margin:0;font:16px/20px serif}" + css + "</style></head><body>" + body + "</body></html>";
    }
    Scene layout(const std::string& body, float height = 400, PageOptions options = {},
                 const std::string& css = {}) const {
        Host host;
        PageCursor cursor(source(body, css), "inline.xhtml", 300, height, host, fonts, options);
        return test::by_words(cursor.finish());
    }
};

bool plain_content(const Scene& scene) {
    return std::ranges::any_of(scene.warnings, [](const auto& w) {
        return w.find("shown as plain content") != std::string::npos; });
}

const Command* word(const Scene& scene, const std::string& text) {
    for (const auto& c : scene.commands)
        if (c.kind == CommandKind::Text && c.text.find(text) != std::string::npos) return &c;
    return nullptr;
}

float left(const Scene& scene, const std::string& text) {
    const auto* c = word(scene, text);
    assert(c);
    return c->box.x;
}
float top(const Scene& scene, const std::string& text) {
    const auto* c = word(scene, text);
    assert(c);
    return c->box.y;
}
float right(const Scene& scene, const std::string& text) {
    const auto* c = word(scene, text);
    assert(c);
    return c->box.x + c->box.width;
}
bool near(float a, float b) { return std::abs(a - b) < .6f; }

void logical_sides(const Fixture& test) {
    const auto at = [&](const std::string& style, const std::string& outer = "") {
        return test.layout("<div" + outer + "><p style='" + style + "'>Word</p></div>");
    };
    assert(near(left(at("margin-inline-start:30px"), "Word"), 30));
    assert(near(left(at("padding-inline: 10px 5px; margin-left: 7px"), "Word"), 17));
    assert(near(right(at("margin-inline-start:30px", " dir='rtl'"), "Word"), 270));
    assert(near(right(at("padding-inline: 10px 5px", " dir='rtl'"), "Word"), 290));
    assert(near(left(at("border-inline-start: 6px solid"), "Word"), 6));
    assert(near(top(at("padding-block: 12px 1px"), "Word"), top(at(""), "Word") + 12));
    // One side by two names: the later declaration holds, or the important one.
    assert(near(left(at("margin-inline-start:30px; margin-left:4px"), "Word"), 4));
    assert(near(left(at("margin-left:4px; margin-inline-start:30px"), "Word"), 30));
    assert(near(left(at("margin-inline-start:30px !important; margin:0"), "Word"), 30));
    assert(near(left(at("--i:30px; margin-inline-start:var(--i); margin-left:4px"), "Word"), 4));
    assert(near(left(at("--i:30px; margin-left:4px; margin-inline-start:var(--i)"), "Word"), 30));
    // Sizes by the axis of the text.
    const auto sized = test.layout("<p style='inline-size:60px'>aaaa bbbb cccc dddd</p>");
    assert(top(sized, "dddd") > top(sized, "aaaa"));
    // In vertical text the first side is the upper one.
    PageOptions vertical;
    vertical.writing_mode = bookcore::WritingMode::VerticalRl;
    const auto down = test.layout("<p>One</p><p style='margin-inline-start:30px;margin-block-start:40px'>Two</p>", 400, vertical);
    assert(near(top(down, "Two") - top(down, "One"), 30));
    assert(near(left(down, "One") - left(down, "Two"), 60));
    // So is the indent of a list, and the space between paragraphs is beside them.
    const auto list = test.layout("<p>One</p><ul><li>Two</li></ul>", 400, vertical);
    assert(near(top(list, "Two") - top(list, "One"), 40) && near(left(list, "One") - left(list, "Two"), 36));
}

void lists(const Fixture& test) {
    const auto scene = test.layout("<div dir='rtl'><ol start='12'><li>Word</li></ol></div>");
    assert(near(right(scene, "Word"), 260));
    // The period is on the left of the number, and both are right of the text.
    const auto* label = word(scene, ".12");
    assert(label && !label->text_node && label->box.x > 262 && label->box.x + label->box.width < 300);
    const auto inside = test.layout("<ol dir='rtl' style='padding:0;list-style-position:inside'><li>Word</li></ol>");
    const auto* mark = word(inside, ".1");
    assert(mark && near(mark->box.x + mark->box.width, 300) && right(inside, "Word") + 4 < mark->box.x);
    assert(word(test.layout("<ol><li>Word</li></ol>"), "1."));
    // The author's padding of either name replaces the default indent.
    assert(near(left(test.layout("<ul style='padding-left:0'><li>Word</li></ul>", 400, {}, "li{list-style:none}"), "Word"), 0));
    assert(near(left(test.layout("<ul style='padding:0 0 0 9px'><li>Word</li></ul>", 400, {}, "li{list-style:none}"), "Word"), 9));
}

void floats(const Fixture& test) {
    const std::string rows = "<tr><td>Cell</td></tr></table><p>Beside the table</p>";
    const auto start = test.layout("<table style='float:left;margin-right:20px'>" + rows);
    assert(!plain_content(start) && left(start, "Beside") > right(start, "Cell") + 19);
    const auto end = test.layout("<table style='float:right'>" + rows);
    assert(!plain_content(end) && left(end, "Beside") < 1 && right(end, "Cell") > 290);
    // A figure whose picture stands in a link, and one of text.
    const auto linked = test.layout("<figure style='float:right;margin:0'><a href='x'><img src='tile.png'/></a>"
                                    "<figcaption>Note</figcaption></figure><p>Beside the figure</p>");
    assert(!plain_content(linked) && left(linked, "Note") > 200 && left(linked, "Beside") < 1);
    assert(!plain_content(test.layout("<figure style='float:left'><p>Quote</p></figure><p>Beside</p>")));
}

void cells(const Fixture& test) {
    // An initial that is floated in ordinary text stands in the line of a cell.
    const auto initial = test.layout("<table><tr><td><p class='i'>Once upon</p></td><td>Next</td></tr></table>", 400, {},
                                     ".i::first-letter{float:left;font-size:32px;line-height:32px}");
    assert(!plain_content(initial) && word(initial, "O") && left(initial, "Next") > left(initial, "upon"));
    // A box without room does not cost the reader the table.
    const auto narrow = test.layout("<table><tr><td>One<table style='width:0'><tr><td></td></tr></table></td><td>Two</td></tr></table>");
    assert(!plain_content(narrow) && left(narrow, "Two") > left(narrow, "One"));
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const Fixture test{[&](std::uint32_t) { return FontCascade{{face}, {GlyphFont{"Serif", 0, 400, false, {}}}}; }};
    logical_sides(test);
    lists(test);
    floats(test);
    cells(test);
}
