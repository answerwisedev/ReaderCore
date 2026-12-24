#if defined(NDEBUG)
#error "Table DOM tests require assertions"
#endif
#include "book/core/html_pages.h"
#include "scene_words.h"

#include <algorithm>
#include <cassert>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;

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
    Box image_size(const std::string& path) override { return path == "x.png" ? Box{0, 0, 30, 20} : Box{}; }
};

struct Fixture {
    const FontResolver& fonts;
    Scene layout(const std::string& body, const std::string& css = "", float width = 320,
                 float height = 240, std::optional<WritingMode> mode = {}, bool plain = false) const {
        Host host;
        const auto source = "<!doctype html><html lang='en'><head><style>"
            "body,p,table,caption,thead,tbody,tfoot,tr,th,td{margin:0;padding:0;border:0;"
            "font:16px/20px serif;text-align:left;vertical-align:top}"
            "table{width:100%;table-layout:fixed;border-spacing:0}" +
            css + "</style></head><body>" + body + "</body></html>";
        PageOptions options;
        options.writing_mode = mode;
        PageCursor cursor(source, "table-dom.xhtml", width, height, host, fonts, options);
        auto scene = cursor.finish();
        assert(plain == std::ranges::any_of(scene.warnings, [](const auto& w) {
            return w.find("shown as plain content") != std::string::npos; }));
        assert(plain || scene.warnings.empty());
        return test::by_words(std::move(scene));
    }

    // Shown as plain text with a diagnostic instead of a grid.
    void plain(const std::string& body, const std::string& css = "",
                                      std::optional<WritingMode> mode = {}) const {
        assert(!layout("<table>" + body + "</table>", css, 320, 240, mode, true).commands.empty());
    }
};

const Box& anchor(const Scene& scene, const std::string& id) {
    const auto match = [&](const auto& a) { return a.id == id; };
    assert(std::count_if(scene.anchors.begin(), scene.anchors.end(), match) == 1);
    return std::find_if(scene.anchors.begin(), scene.anchors.end(), match)->bounds;
}

const Box& fill(const Scene& scene, std::uint32_t color) {
    const auto match = [color](const auto& c) { return c.kind == CommandKind::Fill && c.color == color; };
    assert(std::count_if(scene.commands.begin(), scene.commands.end(), match) == 1);
    return std::find_if(scene.commands.begin(), scene.commands.end(), match)->box;
}

void column_sizing(const Fixture& test) {
    // Later rows influence automatic tracks. A fixed table with auto width
    // also needs intrinsic sizing. An explicit width locks the first row.
    const auto rows = "<table><tr><td id='a'>A</td><td>B</td></tr>"
        "<tr><td style='width:75%'>ABC</td><td>D</td></tr></table>";
    assert(anchor(test.layout(rows), "a").width == 160);
    assert(anchor(test.layout(rows, "table{table-layout:auto}"), "a").width == 240);
    assert(anchor(test.layout(rows, "table{width:auto}"), "a").width == 240);
    const auto words = "<table><tr><td id='a'>ABCDEFGH</td><td>B</td></tr></table>";
    assert(anchor(test.layout(words, "table{table-layout:auto}"), "a").width > 160);
    assert(anchor(test.layout(words), "a").width == 160);

    // A word wider than the page keeps its line: the table is panned. A
    // column with no text still has its insets.
    const auto empty = test.layout("<table><tr><td id='empty'></td><td id='full'>"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ</td></tr></table>",
        "table{table-layout:auto}td{padding:4px}", 300);
    const auto& slot = anchor(empty, "empty");
    const auto& full = anchor(empty, "full");
    assert(slot.width >= 8 && full.x >= slot.x + slot.width && full.x + full.width > 300);
    assert(empty.horizontal_scroll_regions.size() == 1);
    const auto& region = empty.horizontal_scroll_regions.front();
    assert(region.viewport.x == 0 && region.viewport.width == 300 && region.content_width == full.x + full.width);
    std::string painted;
    for (const auto& c : empty.commands) if (c.kind == CommandKind::Text) {
        assert(c.box.x >= full.x + 4 && c.box.x + c.box.width <= full.x + full.width - 3.999f);
        assert(c.scroll_region == region.id);
        painted += c.text;
    }
    assert(painted == "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ");
}

void spacing_and_padding(const Fixture& test) {
    const auto scene = test.layout("<p>Pre</p><table id='t'>"
        "<colgroup span='2' width='60'></colgroup><col/>"
        "<tr><td id='a'>A</td><td id='b'>B</td><td id='c'>C</td></tr>"
        "<tr><td id='ab' colspan='2'>D</td><td>E</td></tr></table><p id='post'>Post</p>",
        "table{width:80%;margin:8px auto 4px;border-spacing:4px 3px}td{padding:2px 4px}");
    const auto& t = anchor(scene, "t");
    const auto& a = anchor(scene, "a");
    const auto& b = anchor(scene, "b");
    const auto& c = anchor(scene, "c");
    const auto& ab = anchor(scene, "ab");
    assert(t.x == 32 && t.width == 256 && t.y == 28 && t.height == 57);
    assert(a.x == t.x + 4 && a.y == t.y + 3 && a.width == 60 && a.height == 24);
    assert(b.x == a.x + a.width + 4 && b.width == 60 && c.x == b.x + b.width + 4);
    assert(c.width == 120 && c.x + c.width + 4 == t.x + t.width);
    assert(ab.x == a.x && ab.y == a.y + a.height + 3 && ab.width == a.width + b.width + 4);
    assert(anchor(scene, "post").y == t.y + t.height + 4);

    const auto body = "<table><tr><td id='s'>A</td><td>B</td></tr></table>";
    const std::string style = "#s{width:60px;height:36px;padding:2px 4px;border:1px solid #123;";
    const auto content = anchor(test.layout(body, style + "box-sizing:content-box}"), "s");
    const auto border = anchor(test.layout(body, style + "box-sizing:border-box}"), "s");
    assert(content.width == 70 && content.height == 42);
    assert(border.width == 60 && border.height == 36);
}

void sparse_spans(const Fixture& test) {
    // Column zero is free but the next column is occupied. The two-column
    // cell must skip the hole. A huge rowspan cannot leak into another group.
    const auto scene = test.layout("<table><tbody><tr><td>A</td><td id='b' rowspan='999999'>B</td>"
        "<td id='c'>C</td><td>D</td></tr><tr style='display:none'><td>Hidden</td></tr>"
        "<tr><td id='e' colspan='2'>E</td></tr></tbody>"
        "<tbody><tr><td id='f' colspan='4'>F</td></tr></tbody></table>", "table{border-spacing:0 3px}");
    const auto& b = anchor(scene, "b");
    const auto& c = anchor(scene, "c");
    const auto& e = anchor(scene, "e");
    const auto& f = anchor(scene, "f");
    assert(e.x == c.x && e.x == 160 && e.width == 160 && e.y == c.y + c.height + 3);
    assert(b.y == c.y && b.height == c.height + 3 + e.height);
    assert(f.x == 0 && f.width == 320 && f.y == e.y + e.height + 3);
    assert(std::none_of(scene.commands.begin(), scene.commands.end(),
                        [](const auto& cmd) { return cmd.text == "Hidden"; }));
}

void layered_styles(const Fixture& test) {
    const auto scene = test.layout("<table><tbody><tr><td>A</td><td>B</td></tr>"
        "<tr id='last'><td>C</td><td id='cell'>D</td></tr></tbody></table>",
        "table{border-spacing:8px;border-collapse:collapse}"
        "tbody{background:#f00;border-left:2px solid #321}"
        "#last{background:rgba(0,0,255,.5);border-right:3px solid #123}"
        "#cell{background:#abcdef}");
    const auto& first = fill(scene, 0xffff0000);
    const auto& second = fill(scene, 0xff7f0080);
    assert(first.width == 320 && second.y == first.y + first.height);
    assert(fill(scene, 0xffabcdef).x == anchor(scene, "cell").x);
    const auto& right = fill(scene, 0xff112233);
    assert(right.x == 317 && right.width == 3 && right.y == second.y);
    unsigned left = 0;
    for (const auto& c : scene.commands) if (c.kind == CommandKind::Fill && c.color == 0xff332211) {
        assert(c.box.x == 0 && c.box.width == 2);
        ++left;
    }
    assert(left == 2);
}

void vertical_geometry(const Fixture& test) {
    // Vertical tables swap inline (vertical Y, CSS height) and block (horizontal X, CSS width).
    // Verify asymmetric margins, padding, border-spacing, col height, caption alignment,
    // border-box conversion and collapsed borders in both vertical-rl and vertical-lr.
    for (auto mode : {WritingMode::VerticalRl, WritingMode::VerticalLr}) {
        const bool rl = mode == WritingMode::VerticalRl;
        const std::string wm = rl ? "vertical-rl" : "vertical-lr";
        const auto scene = test.layout(
            "<p id='pre'>Pre</p>"
            "<table id='t'>"
            "<caption id='cap'>Cap</caption>"
            "<colgroup><col style='height:60px'/><col/></colgroup>"
            "<tr><td id='a'>A</td><td id='b'>B</td></tr>"
            "<tr><td id='ab' colspan='2'>C</td></tr>"
            "</table><p id='post'>Post</p>",
            "body{writing-mode:" + wm + "}"
            "table{width:auto;height:200px;margin:20px 12px 40px 8px;border-spacing:4px 7px}"
            "caption{margin:5px 3px 6px 9px;padding:2px 4px 1px 3px}"
            "td{padding:2px 5px 4px 3px}",
            240, 320, mode);
        const auto& pre = anchor(scene, "pre");
        const auto& cap = anchor(scene, "cap");
        const auto& t = anchor(scene, "t");
        const auto& a = anchor(scene, "a");
        const auto& b = anchor(scene, "b");
        const auto& ab = anchor(scene, "ab");
        const auto& post = anchor(scene, "post");
        // Inline axis (Y): table starts at margin-top=20, height=200.
        assert(t.y == 20 && t.height == 200);
        // Caption sits inside table inline span + caption margin-top(5) .. margin-bottom(6).
        assert(cap.y == 25 && cap.height == 200 - 5 - 6);
        // Column 0 height=60, border-spacing first length=4 along Y.
        assert(a.y == t.y + 4 && a.height == 60);
        assert(b.y == a.y + a.height + 4 && b.y + b.height + 4 == t.y + t.height);
        assert(ab.y == a.y && ab.height == a.height + b.height + 4);
        // Block axis (X): row thickness = line(20) + padding-right(5) + padding-left(3) = 28.
        // Table block size = 7 + 28 + 7 + 28 + 7 = 77.
        assert(a.width == 28 && ab.width == 28 && t.width == 77);
        if (rl) {
            // vertical-rl: pre -> cap -> t -> post progress right-to-left.
            assert(cap.x + cap.width <= pre.x);
            assert(t.x + t.width <= cap.x);
            assert(a.x + a.width == t.x + t.width - 7);
            assert(ab.x + ab.width == a.x - 7);
            assert(post.x + post.width == t.x - 8);
        } else {
            // vertical-lr: pre -> cap -> t -> post progress left-to-right.
            assert(cap.x >= pre.x + pre.width);
            assert(t.x >= cap.x + cap.width);
            assert(a.x == t.x + 7);
            assert(ab.x == a.x + a.width + 7);
            assert(post.x == t.x + t.width + 12);
        }

        // Border-box vs content-box on vertical cells (height = inline, width = block).
        const auto sized = "<table><tr><td id='s'>A</td><td>B</td></tr></table>";
        const std::string box_css = "body{writing-mode:" + wm + "}table{width:auto;height:100%}"
            "#s{height:80px;width:44px;padding:3px 5px 7px 9px;border-top:1px solid #111;"
            "border-right:2px solid #222;border-bottom:3px solid #333;border-left:4px solid #444;";
        const auto cb = anchor(test.layout(sized, box_css + "box-sizing:content-box}", 240, 320, mode), "s");
        const auto bb = anchor(test.layout(sized, box_css + "box-sizing:border-box}", 240, 320, mode), "s");
        // Inline: 80 + pad(3+7) + border(1+3) = 94. Block: 44 + pad(5+9) + border(2+4) = 64.
        assert(cb.height == 94 && cb.width == 64);
        assert(bb.height == 80 && bb.width == 44);

        // Collapsed asymmetric borders keep their physical edges in both vertical directions.
        const auto collapsed = test.layout(
            "<table><tbody><tr><td id='r0'>A</td></tr><tr><td id='r1'>B</td></tr></tbody></table>",
            "body{writing-mode:" + wm + "}table{width:auto;height:100%;border-collapse:collapse;"
            "border-top:2px solid #112233;border-bottom:4px solid #445566;"
            "border-right:3px solid #aa0000;border-left:5px solid #00aa00}",
            240, 320, mode);
        const auto& r0 = anchor(collapsed, "r0");
        const auto& r1 = anchor(collapsed, "r1");
        const auto& right_rule = fill(collapsed, 0xffaa0000);
        const auto& left_rule = fill(collapsed, 0xff00aa00);
        const auto right_x = rl ? r0.x + r0.width - 3 : r1.x + r1.width - 3;
        const auto left_x = rl ? r1.x : r0.x;
        assert(right_rule.width == 3 && right_rule.x == right_x);
        assert(left_rule.width == 5 && left_rule.x == left_x);
        // Physical top and bottom borders appear on both rows.
        unsigned top_rules = 0, bottom_rules = 0;
        for (const auto& c : collapsed.commands) if (c.kind == CommandKind::Fill) {
            if (c.color == 0xff112233) { assert(c.box.y == 0 && c.box.height == 2); ++top_rules; }
            if (c.color == 0xff445566) { assert(c.box.y == 316 && c.box.height == 4); ++bottom_rules; }
        }
        assert(top_rules == 2 && bottom_rules == 2);
    }
}

void rejected_input(const Fixture& test) {
    {
        std::string wide = "<tr>";
        for (int i = 0; i < 257; ++i) wide += "<td>W</td>";
        test.plain(wide + "</tr>");
    }
    test.plain("<colgroup span='257'></colgroup><tr><td>A</td></tr>");
    // Lists keep their markers, a formula its fraction bar, a box its own
    // background, and dotted edges are dots, all inside the grid.
    {
        const auto cell = [&](const std::string& body, const std::string& css = "") {
            return test.layout("<table><tr><td id='c'>" + body + "</td><td>Side</td></tr></table>", css);
        };
        const auto text = [](const Scene& s, std::string_view value) {
            const auto it = std::ranges::find_if(s.commands, [&](const Command& c) {
                return c.kind == CommandKind::Text && c.text == value; });
            assert(it != s.commands.end());
            return it->box;
        };
        const auto fills = [](const Scene& s, std::uint32_t color) {
            return std::ranges::count_if(s.commands, [&](const Command& c) {
                return c.kind == CommandKind::Fill && c.color == color; });
        };
        const auto list = cell("<ol><li>A</li><li>B</li></ol>", "ol{margin:0;padding-left:30px}");
        assert(text(list, "1.").x < text(list, "A").x && text(list, "2.").y == text(list, "B").y);
        assert(text(list, "Side").x == 160 && text(list, "B").y > text(list, "A").y);
        const auto math = cell("Half <math><mfrac><mn>1</mn><mn>2</mn></mfrac></math> done");
        assert(text(math, "1").y < text(math, "2").y && text(math, "done").x < 160);
        const auto box = cell("<div><p>A</p><p style='background:#123456'>B</p></div>");
        assert(fills(box, 0xff123456) == 1);
        assert(cell("A", "td{border:1px dotted #ff0000}").commands.size() > 2);
        const auto photo = cell("<p>A</p><img src='x.png' style='display:block'/><p>B</p>");
        const auto image = std::ranges::find(photo.commands, CommandKind::Image, &Command::kind);
        assert(image != photo.commands.end() && image->box.y >= text(photo, "A").y + 10 &&
               image->box.y + image->box.height <= text(photo, "B").y + 5);
    }
    // Bottom captions (horizontal & vertical) place the caption block after the table.
    {
        const auto sc = test.layout(
            "<table id='t'><caption id='cap' style='caption-side:bottom'>End</caption>"
            "<tr><td id='cell'>A</td></tr></table>");
        const auto& t = anchor(sc, "t");
        const auto& cap = anchor(sc, "cap");
        assert(cap.y >= t.y + t.height - 0.01f);
        const auto scv = test.layout(
            "<table id='t'><caption id='cap' style='caption-side:bottom'>End</caption>"
            "<tr><td id='cell'>A</td></tr></table>",
            "body{writing-mode:vertical-lr}", 320, 240, WritingMode::VerticalLr);
        const auto& tv = anchor(scv, "t");
        const auto& capv = anchor(scv, "cap");
        assert(capv.x >= tv.x + tv.width - 0.01f);
    }
    // Horizontal RTL table mirrors visual column layout while preserving logical cells & collapsed borders.
    {
        const auto sc = test.layout(
            "<table><tr><td id='c1'>One</td><td id='c2'>Two</td></tr></table>",
            "table{direction:rtl;width:200px;border-collapse:collapse}td{border:1px solid #000}");
        const auto& c1 = anchor(sc, "c1");
        const auto& c2 = anchor(sc, "c2");
        assert(c1.x > c2.x && c2.x + c2.width <= c1.x + 0.05f);
    }
    // Vertical table rejections: orthogonal writing mode, vertical RTL table grid, noteref.
    test.plain("<tr><td style='writing-mode:horizontal-tb'>Mix</td></tr>",
                                      "body{writing-mode:vertical-rl}", WritingMode::VerticalRl);
    test.plain("<tr><td>A</td></tr>",
                                      "body{writing-mode:vertical-rl}table{direction:rtl}", WritingMode::VerticalRl);
    // Vertical bidirectional text inside a table cell works cleanly.
    {
        const auto sc = test.layout("<table><tr><td id='rtl' style='direction:rtl'>RTL</td></tr></table>",
                                    "body{writing-mode:vertical-rl}", 320, 240, WritingMode::VerticalRl);
        assert(anchor(sc, "rtl").width > 0);
    }
    // A note reference inside a table is an ordinary link.
    assert(test.layout("<table><tr><td><a role='doc-noteref' href='#n'>1</a></td></tr></table>",
                       "body{writing-mode:vertical-rl}", 320, 240, WritingMode::VerticalRl).links.size() == 1);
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
    const Fixture test{fonts};
    column_sizing(test);
    spacing_and_padding(test);
    sparse_spans(test);
    layered_styles(test);
    vertical_geometry(test);
    rejected_input(test);
}
