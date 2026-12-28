#if defined(NDEBUG)
#error "Surface tests require assertions"
#endif
// Boxes on one scrolling surface, checked against where a browser puts them.
#include "book/core/html_interaction.h"
#include "book/core/html_pages.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>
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
    Box image_size(const std::string&) override { return {0, 0, 100, 60}; }
};

struct Surface {
    const FontResolver& fonts;
    std::string css;
    Scene operator()(const std::string& body, float width = 200) const {
        Host host;
        PageOptions options;
        options.continuous = true;
        const auto source = "<style>*{margin:0;padding:0}body{font:16px/20px serif}table{border-spacing:0}" + css +
                            "</style><body>" + body + "</body>";
        auto scene = PageCursor(source, "surface.xhtml", width, 64, host, fonts, options).finish();
        assert(std::is_sorted(scene.fragmentation_breaks.begin(), scene.fragmentation_breaks.end(),
                              [](const auto& a, const auto& b) { return a.y < b.y; }));
        return scene;
    }
};

const Box& anchor(const Scene& scene, const std::string& id) {
    const auto it = std::find_if(scene.anchors.begin(), scene.anchors.end(), [&](const auto& a) { return a.id == id; });
    assert(it != scene.anchors.end());
    return it->bounds;
}

const Command& text(const Scene& scene, const std::string& value) {
    const auto it = std::find_if(scene.commands.begin(), scene.commands.end(), [&](const auto& c) {
        return c.kind == CommandKind::Text && c.text == value;
    });
    assert(it != scene.commands.end());
    return *it;
}

Box fill(const Scene& scene, std::uint32_t color) {
    Box all{};
    bool any = false;
    for (const auto& c : scene.commands) {
        if (c.kind != CommandKind::Fill || c.color != color) continue;
        if (!any) all = c.box;
        else {
            const float right = std::max(all.x + all.width, c.box.x + c.box.width);
            const float bottom = std::max(all.y + all.height, c.box.y + c.box.height);
            all.x = std::min(all.x, c.box.x), all.y = std::min(all.y, c.box.y);
            all.width = right - all.x, all.height = bottom - all.y;
        }
        any = true;
    }
    assert(any);
    return all;
}

bool near(float a, float b, float by = .02f) { return std::abs(a - b) <= by; }
bool near(const Box& a, const Box& b) {
    return near(a.x, b.x) && near(a.y, b.y) && near(a.width, b.width) && near(a.height, b.height);
}

constexpr std::uint32_t yellow = 0xffffff00, red = 0xffff0000;

// An id names the first element that has it.
void repeated_ids(const FontResolver& fonts) {
    const auto scene = Surface{fonts, ""}("<p>A</p><h2 id='x'>B</h2><p id='x'>C</p><div id='x'><p>D</p></div>");
    assert(scene.anchors.size() == 1 && near(anchor(scene, "x"), {0, 20, 200, 20}));
}

// A line of a spanning cell stands in its middle, across the edge of two
// rows, and over the color of the second one. Pages keep such rows together.
void spanning_cells(const FontResolver& fonts) {
    const std::string css = "table{border-collapse:collapse}td{padding:0;background:none}",
        rows = "<table><tr style='background:#f00'><td id='a' rowspan='2'>A</td><td>B</td></tr>"
               "<tr style='background:#0f0'><td>C</td></tr></table>";
    const auto scene = Surface{fonts, css}(rows);
    const auto middle = [](const Command& c) { return c.box.y + c.box.height / 2; };
    assert(std::abs(middle(text(scene, "A")) - 20) < .5f && std::abs(middle(text(scene, "C")) - 30) < .5f);
    assert(near(anchor(scene, "a"), {0, 0, anchor(scene, "a").width, 40}));
    assert(fill(scene, 0xffff0000).height == 40 && fill(scene, 0xff00ff00).x > 0);
    assert(std::ranges::none_of(scene.fragmentation_breaks, [](const auto& b) { return b.y == 20; }));

    Host host;
    const auto source = "<style>*{margin:0;padding:0}body{font:16px/20px serif}table{border-spacing:0}" + css +
                        "</style><body><p>1</p><p>2</p>" + rows + "</body>";
    const auto paged = PageCursor(source, "surface.xhtml", 200, 64, host, fonts, PageOptions{}).finish();
    assert(text(paged, "B").box.y >= 64 && text(paged, "A").box.y < text(paged, "C").box.y);
}

// Marks painted under the text keep out of a formula, whose nodes name a
// range of commands: the scene can be saved.
void marked_formula(const FontResolver& fonts) {
    const std::string math = "<math><mfrac><mn>2</mn><mn>3</mn></mfrac></math>";
    for (const std::string body : {"<p><a href='#x'>A " + math + "</a></p>", "<p><u>A " + math + " B</u> " + math + "</p>",
                                   "<p><s>" + math + " A " + math + "</s></p>"}) {
        const auto scene = Surface{fonts, "a{text-decoration:underline}"}(body);
        const auto saved = serialize_scene(scene);
        assert(serialize_scene(deserialize_scene(saved)) == saved);
        std::uint32_t end = 0;
        for (const auto& f : scene.math) {
            const auto& all = f.nodes.front();
            assert(all.command_begin >= end);
            end = all.command_end;
            for (auto i = all.command_begin; i < end; ++i)
                assert(scene.commands[i].kind == CommandKind::Text || scene.commands[i].kind == CommandKind::Fill);
        }
    }
}

// What a scene holds in vertical text, or after a hyphen that ends a line of
// its own style, can be saved.
void saved_details(const FontResolver& fonts) {
    for (const std::string source : {
             "<html style='writing-mode:vertical-rl'><body><p style='text-shadow:1px 1px #888'>A B</p></body></html>",
             "<html><head><style>p::first-line{font-size:20px}</style></head><body><p>A photo of the un&#xAD;in "
             "transport&#xAD;ation un&#xAD;includ&#xAD;ed office</p></body></html>",
             "<html><body><style>rt{font-size:40px}</style><p>\xe7\xb5\xa7<ruby>\xe7\xb5\xa7<rt>\xe3\x81\x82</rt></ruby></p></body></html>"})
        for (float width = 90; width < 260; width += 9) {
            Host host;
            PageOptions options;
            options.continuous = true;
            const auto saved = serialize_scene(PageCursor(source, "saved.xhtml", width, 600, host, fonts, options).finish());
            assert(serialize_scene(deserialize_scene(saved)) == saved);
        }
}

// White space around a picture's address does not count.
void padded_address(const FontResolver& fonts) {
    const auto scene = Surface{fonts, "img{width:20px;height:20px}"}("<p>A<img src=' note.png\n'/></p>");
    assert(std::ranges::any_of(scene.commands, [](const Command& c) {
        return c.kind == CommandKind::Image && c.text == "note.png"; }));
}

// A background made as wide as the page by negative margins and as much
// padding leaves its text in line with the text around it.
void full_width_band(const FontResolver& fonts) {
    const Surface layout{fonts, "body{padding:0 16px}div{margin:0 -32px;background:#d12030}"};
    const auto scene = layout("<p>A</p><div style='padding:0 32px'><p>B</p></div><div style='padding:0 20px'>C</div>"
                              "<div style='padding:0 40px'>D</div>");
    assert(near(text(scene, "A").box.x, 16) && near(text(scene, "B").box.x, 16));
    assert(near(text(scene, "C").box.x, 4) && near(text(scene, "D").box.x, 24));
}

// A border without a colour still takes its room on the line.
void clear_borders(const FontResolver& fonts) {
    const Surface layout{fonts, "span{border:solid transparent;border-width:0 20px}"};
    for (const std::string style : {"", "display:inline-block"}) {
        const auto scene = layout("<p>A<span style='" + style + "'>B</span>C</p>");
        const auto &a = text(scene, "A").box, &b = text(scene, "B").box, &c = text(scene, "C").box;
        assert(near(b.x, a.x + a.width + 20) && near(c.x, b.x + b.width + 20));
    }
}

// Words that may break anywhere keep their kerning and ligatures.
void break_all(const FontResolver& fonts) {
    const auto lay = [&](const std::string& css, float width) {
        const std::string words = "AVAVAV Tomato To fly", html = "<p>" + words + " " + words + " " + words + "</p>";
        return Surface{fonts, "p{" + css + "}"}(html, width);
    };
    const auto extent = [](const auto& scene) {
        float right = 0;
        std::string all;
        std::size_t lines = 0;
        float at = -1;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text || c.text.empty()) continue;
            right = std::max(right, c.box.x + c.box.width);
            all += c.text;
            if (c.box.y > at + 1) ++lines, at = c.box.y;
        }
        std::erase(all, ' ');
        return std::tuple(right, all, lines);
    };
    const auto [plain, text, one] = extent(lay("", 2000));
    const auto [wide, same, still] = extent(lay("word-break:break-all", 2000));
    assert(near(plain, wide) && text == same && one == 1 && still == 1);
    // The usual style sheet of a Chinese book adds space between ideographs,
    // never between the letters of a word.
    const auto wide_line = Surface{fonts, "p{text-align:justify;text-justify:inter-ideograph;word-break:break-all}"}(
        "<p>\u4e2dTomato\u4e2d<br/>\u4e2dTomato\u4e2dTomato\u4e2dTomato\u4e2dTomato\u4e2dTomato</p>", 100);
    assert(std::ranges::any_of(wide_line.commands, [](const auto& c) { return c.text.find("Tomato") != std::string::npos; }));
    // A line as wide as its text holds all of it.
    assert(std::get<2>(extent(lay("word-break:break-all", std::ceil(plain)))) == 1);
    for (float width = 40; width < 200; width += 7) {
        const auto [right, broken, lines] = extent(lay("word-break:break-all", width));
        assert(broken == text && right <= width + .1f && lines <= std::size_t(plain / (width - 18)) + 1);
    }
}

// Whatever moves a box moves the outline of what it draws.
void moved_paths(const FontResolver& fonts) {
    const Surface layout{fonts, "b{display:inline-block;width:30px;height:20px;box-shadow:2px 2px 8px red}"
                                "u{text-shadow:1px 1px 2px red}p{margin:0}"};
    const std::string box = "<b></b><u>x</u>";
    for (const std::string body : {"<p>" + box + "</p>", "<table><tr><td style='padding:9px 0 0 60px'>" + box + "</td></tr></table>",
             "<table><tr><td style='padding:9px 0 0 60px'><div>" + box + "</div></td></tr></table>",
             "<div style='float:right'>" + box + "</div>", "<div style='position:relative;left:70px;top:9px'>" + box + "</div>",
             "<div style='display:flex'><div style='width:70px'>a</div><div>" + box + "</div></div>",
             "<div style='columns:2;column-gap:0'><p>a</p><p>" + box + "</p></div>"}) {
        const auto scene = layout("<p>a</p>" + body);
        std::size_t seen = 0;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::BoxShadow && c.kind != CommandKind::TextDecorationShadow) continue;
            ++seen;
            for (std::size_t i = 0; i < c.path.size();) {
                const auto op = c.path[i++];
                for (int n = op == 3 ? 0 : op == 2 ? 3 : 1; n--; i += 2)
                    assert(c.path[i] >= c.box.x - .1f && c.path[i] <= c.box.x + c.box.width + .1f &&
                           c.path[i + 1] >= c.box.y - .1f && c.path[i + 1] <= c.box.y + c.box.height + .1f);
            }
        }
        assert(seen >= 2);
    }
}

// A box in a cell may have a shadow or an outline and nothing else.
void cell_box_looks(const FontResolver& fonts) {
    const Surface layout{fonts, "div{height:20px}"};
    const auto drawn = [&](const std::string& css) {
        return layout("<table><tr><td><div style='" + css + "'>x</div></td></tr></table>").commands.size();
    };
    assert(drawn("box-shadow:2px 2px 8px red") > drawn("") && drawn("outline:1px solid red") > drawn(""));
}

// A note's mark stays with the word before it. Words of the text that lead
// to a note break like any others.
void note_words(const FontResolver& fonts) {
    const Surface layout{fonts, "p{margin:0}"};
    const std::string link = "<a epub:type='noteref' href='#n'>";
    const auto lines = [&](const std::string& call) {
        const auto scene = layout("<p>\u4e2d\u4e2d\u4e2d" + link + call + "</a>\u4e2d\u4e2d</p><p id='n'>x</p>", 50);
        std::string first;
        const auto top = std::ranges::find_if(scene.commands, [](const auto& c) { return c.kind == CommandKind::Text && !c.text.empty(); });
        for (const auto& c : scene.commands)
            if (c.kind == CommandKind::Text && std::abs(c.box.y - top->box.y) < 8) first += c.text;
        return first;
    };
    assert(lines("\u4e2d\u4e2d") == "\u4e2d\u4e2d\u4e2d");
    assert(lines("[1]") == "\u4e2d\u4e2d");
}

// Columns as wide as their longest word keep it whole, wherever they start.
void whole_words(const FontResolver& fonts) {
    for (int inset = 0; inset < 24; ++inset) {
        const Surface layout{fonts, "table{width:100%;border-collapse:collapse}td{padding:2px " +
                                        std::to_string(5 + inset * .13) + "px}"};
        const auto scene = layout("<table><tr><td>Keyword</td><td>Page Size</td><td>Keyword</td><td>Page Size</td>"
                                  "<td>Keyword</td><td>Page Size</td></tr></table>");
        assert(std::ranges::count_if(scene.commands, [](const auto& c) { return c.text == "Keyword"; }) == 3);
    }
}

// A list marker stands outside the item's border and padding.
void list_markers(const FontResolver& fonts) {
    const Surface layout{fonts, "ol,ul{padding:0 0 0 60px}li{padding-left:20px;border-left:2px solid #888}"};
    for (const std::string body : {"<ul><li>A</li></ul>", "<ul><li><p style='margin:0 0 0 7px'>A</p></li></ul>",
                                   "<ul><li style='list-style:square'>A</li></ul>"}) {
        const auto scene = layout(body);
        const bool square = body.find("square") != std::string::npos;
        const auto dot = std::ranges::find_if(scene.commands, [&](const Command& c) {
            return square ? c.kind == CommandKind::Fill && near(c.box.width, c.box.height) : c.kind == CommandKind::Ellipse; });
        assert(dot != scene.commands.end() && dot->box.width > 3 && near(dot->box.width, dot->box.height));
        assert(dot->box.x > 40 && dot->box.x + dot->box.width < 60 - 5);
        assert(text(scene, "A").box.x >= 82);
    }
    const auto numbers = layout("<ol><li>A</li></ol>");
    const auto& number = text(numbers, "1.");
    assert(number.box.x + number.box.width < 60 && number.box.x + number.box.width > 50);
    const auto inside = layout("<ul style='list-style-position:inside'><li>A</li></ul>");
    const auto dot = std::ranges::find(inside.commands, CommandKind::Ellipse, &Command::kind);
    assert(dot != inside.commands.end() && near(dot->box.x, 82) && dot->box.x + dot->box.width < text(inside, "A").box.x);
    // Without room on the page the marker goes before the text.
    const auto tight = layout("<ul style='padding:0'><li style='padding:0;border:0'>A</li></ul>");
    assert(text(tight, "A").box.x > 5);
}

// Text beside or inside a float is kept where lines have no height.
void flat_lines(const FontResolver& fonts) {
    const Surface layout{fonts, "body{line-height:0}div{float:left}"};
    for (const std::string body : {"<div>A</div>B", "<div style='line-height:20px'>A</div>B"}) {
        const auto scene = layout(body);
        assert(near(text(scene, "A").box.x, 0) && text(scene, "B").box.x > 0 && scene.fragmentation_breaks.size() >= 2);
    }
}

bool said(const Scene& scene, const std::string& words) {
    return std::ranges::any_of(scene.warnings, [&](const auto& w) { return w.find(words) != std::string::npos; });
}

// Side margins of the page that leave no room for text take half of it, each
// side its share. Those above and below are dropped.
void impossible_margins(const FontResolver& fonts) {
    auto scene = Surface{fonts, "body{padding:4000px}"}("<p>A</p>");
    assert(near(text(scene, "A").box.x, 50));
    scene = Surface{fonts, "body{margin:0 15em 0 5em}"}("<p>A</p>");
    assert(near(text(scene, "A").box.x, 25) && said(scene, "side margins narrowed"));
    // Margins that leave enough are the reader's or the author's own.
    scene = Surface{fonts, "body{margin:0 48px}"}("<p>A</p>");
    assert(near(text(scene, "A").box.x, 48) && scene.warnings.empty());
}

// Indents made for a wide page leave text half of a narrow one.
void narrow_indents(const FontResolver& fonts) {
    auto scene = Surface{fonts, "#q{margin:0 40px}p{padding-left:180px}"}("<div id='q'><p>A</p></div><div>B</div>");
    assert(text(scene, "A").box.x > 60 && text(scene, "A").box.x < 100 && near(text(scene, "B").box.x, 0));
    assert(said(scene, "side margins narrowed") && !said(scene, "plain content"));

    // What was indented more than its neighbours still is.
    scene = Surface{fonts, "p{margin:0}"}("<p style='margin-left:100px'>A</p><p style='margin-left:130px'>B</p>"
                                          "<p style='margin-left:190px'>C</p><p style='margin-left:900px'>D</p>");
    assert(near(text(scene, "A").box.x, 100) && text(scene, "B").box.x > 105 && text(scene, "B").box.x < 130 &&
           text(scene, "C").box.x > text(scene, "B").box.x + 5 && text(scene, "D").box.x > text(scene, "C").box.x + 5 &&
           text(scene, "D").box.x < 150);

    // Boxes in boxes keep being indented, however many there are.
    std::string open, close;
    for (int i = 0; i < 12; ++i) {
        open += "<div style='padding-left:40px'><p>" + std::string(1, char('A' + i)) + "</p>";
        close += "</div>";
    }
    scene = Surface{fonts, ""}(open + close);
    for (int i = 0; i < 5; ++i)
        assert(text(scene, std::string(1, char('A' + i))).box.x < text(scene, std::string(1, char('B' + i))).box.x);
    assert(near(text(scene, "B").box.x, 80) && text(scene, "L").box.x < 180 && !said(scene, "plain content"));

    // Room for the text is measured inside the borders, which stay.
    scene = Surface{fonts, "p{margin:0 100px;border:solid 10px red}"}("<p>A</p>");
    assert(text(scene, "A").box.x > 50 && text(scene, "A").box.x < 75);

    // Indents in a box that is narrow on purpose are judged by its width.
    for (const std::string box : {"float:left;width:80px", "width:80px"}) {
        scene = Surface{fonts, "ul{padding-left:36px}"}("<div style='" + box + "'><ul><li>A</li></ul></div><p>B</p>");
        assert(near(text(scene, "A").box.x, 36) && scene.warnings.empty());
    }

    // Inline margins that leave no room for a letter beside them.
    scene = Surface{fonts, "span{margin-left:195px}b{padding-left:30px}"}("<p><span>A</span></p><p><b>B</b></p>");
    assert(near(text(scene, "A").box.x, 100) && near(text(scene, "B").box.x, 30) && !said(scene, "plain content"));
    scene = Surface{fonts, "span{margin-left:80px}"}("<p><span><span>A</span></span></p>");
    assert(near(text(scene, "A").box.x, 100));

    // A box as narrow as it was asked to be is not widened.
    scene = Surface{fonts, "p{width:30px;margin-left:120px}"}("<p>A</p>");
    assert(near(text(scene, "A").box.x, 120) && scene.warnings.empty());
    scene = Surface{fonts, "p{max-width:40px;margin:0 auto}"}("<p>A</p>");
    assert(near(text(scene, "A").box.x, 80) && scene.warnings.empty());
}

// Letters changed by a style join in a right-to-left context as well.
void transformed_context(const FontResolver& fonts) {
    const auto scene = Surface{fonts, "span{text-transform:lowercase}"}(
        "<p>\xd8\xb9\xd8\xb1\xd8\xa8 <span>ABC</span> \xd8\xb9\xd8\xb1\xd8\xa8</p>");
    assert(std::ranges::any_of(scene.commands, [](const auto& c) { return c.text.find('b') != std::string::npos && c.text_node; }));
}

// Columns begin with their first line, without the margin at the break.
void column_tops(const FontResolver& fonts) {
    const auto scene = Surface{fonts, "p{margin:0 0 10px}#c{column-count:2;column-gap:0}"}(
        "<div id='c'><p>A</p><p>B</p><p>C</p><p>D</p></div>");
    assert(text(scene, "A").box.y == text(scene, "C").box.y && text(scene, "B").box.y == text(scene, "D").box.y);
}

// From right to left, boxes begin at the right edge.
void right_to_left_boxes(const FontResolver& fonts) {
    const auto scene = Surface{fonts, "table{width:50px}"}(
        "<div style='direction:rtl'><table id='a'><tr><td>A</td></tr></table>"
        "<table id='b' style='margin-right:auto'><tr><td>B</td></tr></table></div>");
    assert(text(scene, "A").box.x > 150 && text(scene, "B").box.x < 50);
}

// A table is one box: it stands beside floats that leave it room (CSS 2 9.5).
void table_beside_float(const FontResolver& fonts) {
    for (const bool left : {true, false}) {
        const Surface layout{fonts, std::string("#f{float:") + (left ? "left" : "right") + ";width:80px;height:50px}"
                                    "#t{table-layout:fixed;width:60px;margin:0 auto}"};
        const auto scene = layout("<div id='f'></div><table id='t'><tr><td>A</td></tr></table><p>B</p>");
        assert(near(anchor(scene, "t"), {left ? 110.f : 30.f, 0, 60, 20}));
        assert(near(text(scene, "B").box.x, left ? 80 : 0) && text(scene, "B").box.y < 40);
        // Without room it goes below, where its margins centre it on the page.
        const auto wide = layout("<div id='f'></div><table id='t' style='width:140px'><tr><td>A</td></tr></table>");
        assert(near(anchor(wide, "t"), {30, 50, 140, 20}));
    }
}

void table_sizes(const FontResolver& fonts) {
    const Surface layout{fonts, "table{width:100%;height:100px}"};
    auto scene = layout("<table id='t'><tr><td id='a'>A</td></tr><tr><td id='b'>B<br/>C</td></tr></table>");
    assert(near(anchor(scene, "t").height, 100));
    assert(near(anchor(scene, "a").height, 100.f / 3) && near(anchor(scene, "b").height, 200.f / 3));
    // Rows with a height of their own keep it.
    scene = layout("<table id='t'><tr style='height:30px'><td id='a'>A</td></tr><tr><td id='b'>B</td></tr></table>");
    assert(near(anchor(scene, "a").height, 30) && near(anchor(scene, "b").height, 70));
    // A percentage in a fixed layout is of the table, before padding.
    scene = Surface{fonts, "table{table-layout:fixed;width:200px}td{padding:0 4px}"}(
        "<table><tr><td id='a' style='width:25%'>A</td><td id='b'>B</td></tr></table>");
    assert(near(anchor(scene, "a").width, 58) && near(anchor(scene, "b").width, 142));
}

FragmentationRule rule_at(const Scene& scene, float y) {
    for (const auto& stop : scene.fragmentation_breaks) if (near(stop.y, y, .5f)) return stop.rule;
    return FragmentationRule::Prohibit;
}

void table_stops(const FontResolver& fonts) {
    const std::string rows = "<table id='t'><tr><td>A</td></tr><tr><td>B</td></tr></table><p>C</p>";
    assert(rule_at(Surface{fonts, ""}(rows), 20) == FragmentationRule::Allow);
    assert(rule_at(Surface{fonts, "table{break-inside:avoid}"}(rows), 20) == FragmentationRule::Avoid);
}

// A float that fits on a screen is not cut: the screen can end above it.
void float_stops(const FontResolver& fonts) {
    const Surface layout{fonts, "#f{float:left;width:40px;background:#f00}"};
    const auto scene = layout("<p>A</p><div id='f' style='height:40px'></div><p>B</p><p>C</p><p>D</p>");
    assert(rule_at(scene, 20) == FragmentationRule::Allow && rule_at(scene, 40) == FragmentationRule::Prohibit);
    assert(rule_at(scene, 60) == FragmentationRule::Allow);
    const auto tall = layout("<p>A</p><div id='f' style='height:100px'></div><p>B</p><p>C</p><p>D</p>");
    assert(rule_at(tall, 40) == FragmentationRule::Avoid && rule_at(tall, 60) == FragmentationRule::Avoid);
    // The same between columns.
    const auto columns = layout("<div style='column-count:2'><div id='f' style='height:60px'></div>"
                                "A<br/>B<br/>C<br/>D<br/>E<br/>F<br/>G<br/>H</div>");
    for (const auto& stop : columns.fragmentation_breaks) assert(stop.y < .5f || stop.y > 59.5f);
}

// An item that is not stretched is no higher than its content.
void flex_alignment(const FontResolver& fonts) {
    const std::string body = "<div id='r'><p id='a'>A</p><p id='b'>B<br/>C<br/>D</p></div><p>Z</p>";
    const std::string css = "#r{display:flex}#a{background:#ff0;padding:3px}";
    for (const auto& [align, top, height] : std::vector<std::tuple<std::string, float, float>>{
             {"stretch", 0, 60}, {"flex-start", 0, 26}, {"center", 17, 26}, {"flex-end", 34, 26}, {"baseline", 0, 26}}) {
        const auto scene = Surface{fonts, css + "#r{align-items:" + align + "}"}(body);
        const auto box = fill(scene, yellow);
        assert(near(box.y, top) && near(box.height, height));
        assert(near(anchor(scene, "a").y, top) && near(anchor(scene, "a").height, height));
        assert(near(text(scene, "Z").box.y, align == "baseline" ? 65 : 62));
    }
    // In a container with a height of its own, also one given as a percentage.
    for (const std::string tall : {"height:100px", "min-height:100px", "box-sizing:border-box;height:104px;padding:2px 0"}) {
        const auto scene = Surface{fonts, css + "#r{align-items:center;" + tall + "}"}(body);
        const float lead = tall[0] == 'b' ? 2 : 0;
        assert(near(fill(scene, yellow).y, 37 + lead) && near(anchor(scene, "b").y, 20 + lead));
    }
    const auto half = Surface{fonts, css + "#r{align-items:center;height:50%}"}("<div style='height:200px'>" + body + "</div>");
    assert(near(fill(half, yellow).y, 37));
    // The height of an item is that of its box.
    const auto own = Surface{fonts, css + "#a{height:30px}"}(body);
    assert(near(fill(own, yellow), {0, 0, fill(own, yellow).width, 36}));
}

void column_boxes(const FontResolver& fonts) {
    const Surface layout{fonts, "#c{column-count:2;column-gap:20px;background:#ff0;height:90px}"};
    const auto scene = layout("<div id='c'>A<br/>B<br/>C<br/>D</div><p>Z</p>");
    assert(near(fill(scene, yellow), {0, 0, 200, 90}) && scene.warnings.empty());
    assert(near(text(scene, "C").box.x, 110) && near(text(scene, "C").box.y, text(scene, "A").box.y));
    assert(near(text(scene, "Z").box.y, 92));
}

// Boxes that clip their overflow begin where their floats do and hold them.
void clipping_box_holds_floats(const FontResolver& fonts) {
    const Surface layout{fonts, "#b{margin:10px;background:#ff0;overflow:hidden}#f{float:left;width:50px;height:40px;background:#f00}"};
    auto scene = layout("<div id='b'><div id='f'></div></div><p>A</p>");
    assert(near(fill(scene, yellow), {10, 10, 180, 40}) && near(fill(scene, red), {10, 10, 50, 40}));
    assert(near(text(scene, "A").box.y, 62));
    scene = layout("<div id='b' style='height:60px'><div id='f'></div></div><p>A</p>");
    assert(near(fill(scene, yellow), {10, 10, 180, 60}) && near(fill(scene, red), {10, 10, 50, 40}));
}

std::string hits(const Scene& scene, float x, float y) {
    for (const auto& l : scene.links)
        if (x >= l.bounds.x && y >= l.bounds.y && x < l.bounds.x + l.bounds.width && y < l.bounds.y + l.bounds.height)
            return l.href;
    return {};
}

// The boxes in a float look as they do elsewhere.
void float_box_looks(const FontResolver& fonts) {
    const Surface layout{fonts, "#f{float:left;width:100px}#o{background:#ff0;padding:10px}#i{background:#f00;padding:5px}"
                                "img{width:20px;height:10px;margin:4px 0;display:block}"};
    // One box around several blocks is painted once, beneath the inner ones.
    auto scene = layout("<div id='f'><div id='o'><div id='i'>A</div><p>B</p></div></div>");
    assert(std::ranges::count_if(scene.commands, [](const auto& c) { return c.kind == CommandKind::Fill && c.color == yellow; }) == 1);
    const auto outer = fill(scene, yellow), inner = fill(scene, red);
    assert(near(outer.x, 0) && near(outer.y, 0) && near(outer.width, 100) && near(inner.x, 10) && near(inner.y, 10) &&
           near(inner.width, 80) && near(outer.height, 20 + inner.height + inner.height - 10));
    // Padding around a picture takes its place.
    scene = layout("<div id='f'><div id='o'><img src='i'/><p>B</p></div></div>");
    const auto picture = std::ranges::find(scene.commands, CommandKind::Image, &Command::kind);
    assert(picture != scene.commands.end() && near(picture->box.x, 10) && near(picture->box.y, 14) && near(fill(scene, yellow).y, 0));
    // Shadows, corners and opacity.
    scene = layout("<div id='f'><div style='border-radius:5px;background:#f00;box-shadow:0 0 4px #000;opacity:.5'>A</div><p>B</p></div>");
    const auto has = [&](CommandKind kind) { return std::ranges::find(scene.commands, kind, &Command::kind) != scene.commands.end(); };
    assert(has(CommandKind::BoxShadow) && has(CommandKind::ClipPath) && has(CommandKind::OpacityBegin) && scene.warnings.empty());
    // A float without a width is as wide as the box of a given width in it.
    scene = layout("<div style='float:left;background:#ff0'><div style='width:60px;margin-left:10px;background:#f00'>A</div></div>");
    assert(near(fill(scene, yellow).width, 70) && near(fill(scene, red).width, 60) && near(fill(scene, red).x, 10));
    scene = layout("<div style='float:left;background:#ff0'><div style='float:left;width:60px;height:30px;background:#f00'></div></div>");
    assert(near(fill(scene, red).width, 60) && near(fill(scene, red).height, 30) && near(fill(scene, yellow).width, 60));
}

// Blocks stand as far apart in a cell, an atomic box and a float as on the page.
void one_stack_everywhere(const FontResolver& fonts) {
    const Surface layout{fonts, ""};
    const auto within = [](std::string around, const std::string& content) { return around.replace(around.find('$'), 1, content); };
    const std::string page = "<div>$</div>";
    const std::vector<std::string> containers{"<table><tr><td>$</td></tr></table>", "<div style='display:inline-block'>$</div>",
        "<div style='display:flex'><div>$</div></div>", "<div style='float:left;width:150px'>$</div>",
        "<div style='float:right'>$</div>", "<div style='float:left'><table><tr><td>$</td></tr></table></div>"};
    const auto distance = [](const Scene& scene) { return text(scene, "B").box.y - text(scene, "A").box.y; };
    const std::vector<std::pair<std::string, float>> cases{
        {"<p style='margin-bottom:10px'>A</p><p style='margin-top:30px'>B</p>", 50},
        {"<p>A</p><p style='margin-top:-8px'>B</p>", 12},
        {"<p style='margin-bottom:-8px'>A</p><p style='margin-top:20px'>B</p>", 32},
        // Margins adjoin through an empty block, unless it has any height.
        {"<p style='margin-bottom:10px'>A</p><p id='e' style='margin:30px 0'></p><p style='margin-top:20px'>B</p>", 50},
        {"<p>A</p><p id='e' style='padding:5px'></p><p>B</p>", 30},
        {"<p>A</p><p style='height:15px'></p><p>B</p>", 35},
        // Declared heights, also of a box around others.
        {"<p style='height:50px'>A</p><p>B</p>", 50},
        {"<p style='height:50%'>A</p><p>B</p>", 20},
        {"<div style='min-height:70px'><p>A</p></div><p>B</p>", 70},
        {"<div style='height:70px;padding:5px'><div style='min-height:30px'><p>A</p></div></div><p>B</p>", 75},
        {"<div style='min-height:70px'><p>A</p><p id='e'></p></div><p>B</p>", 70},
        {"<div style='height:40px'><p>A</p><p>x</p><p>x</p></div><p style='margin-top:-10px'>B</p>", 50},
    };
    for (const auto& [content, expected] : cases) {
        for (const auto& container : containers) {
            const auto scene = layout(within(container, content));
            assert(near(distance(scene), expected));
            if (content.find("'e'") != content.npos) {
                const auto& empty = anchor(scene, "e");
                assert(empty.y >= text(scene, "A").box.y && empty.y <= text(scene, "B").box.y);
            }
        }
        assert(near(distance(layout(within(page, content))), expected));
    }
    // The boxes that grow are painted at that height, and those inside are not.
    for (const auto& container : containers) {
        const auto scene = layout(within(container, "<div style='height:70px;background:#ff0'><p style='background:#f00'>A</p></div><p>B</p>"));
        assert(near(fill(scene, yellow).height, 70) && near(fill(scene, red).height, 20));
    }
    // A caption keeps to its table, and does not make a float wider.
    for (const auto& container : containers) {
        const auto scene = layout(within(container, "<table style='width:60px;background:#f00'><caption>A<br/>B</caption><tr><td>x</td></tr></table>"));
        assert(text(scene, "B").box.x < fill(scene, red).x + 60);
    }
}

// A declared height taller than the page ends with it, and what follows goes on.
void tall_float(const FontResolver& fonts) {
    Host host;
    const std::string source = "<style>*{margin:0;padding:0}body{font:16px/20px serif}</style><body><div style='float:left;width:90px'>"
                               "<div style='min-height:500px;background:#ff0'><p>A</p></div><p>B</p></div></body>";
    const auto scene = PageCursor(source, "tall.xhtml", 200, 64, host, fonts).finish();
    assert(text(scene, "A").box.y < 64 && text(scene, "B").box.y >= 64 && text(scene, "B").box.y < 128);
    assert(fill(scene, yellow).height <= 64.02f && scene.warnings.empty());
}

// What stands in a line does not change how the text after it is laid out.
void text_after_inline_boxes(const FontResolver& fonts) {
    const Surface layout{fonts, "b{display:inline-block;width:10px;height:10px}.f{border:2px solid #f00;padding:0 8px}"
                                "div{width:60px}"};
    // The box around both keeps its end.
    const auto framed = layout("<p><span class='f'>a <b>x</b> c</span>z</p>");
    const auto &c = text(framed, "c"), &z = text(framed, "z");
    assert(near(z.box.x, c.box.x + c.box.width + 10) && near(fill(framed, red).x + fill(framed, red).width, z.box.x, 1));
    // A long word runs out of its narrow box, not off the page.
    const std::string word = "Internationalization";
    assert(text(layout("<div>x " + word + "</div>"), word).box.x == 0);
    assert(text(layout("<div><b>x</b> " + word + "</div>"), word).box.x == 0);
}

// A box whose text begins or ends with a space that collapses has both of
// its sides, around what is left of it.
void collapsed_space_in_boxes(const FontResolver& fonts) {
    const Surface layout{fonts, ".f{background:#ff0;border:2px solid #f00;padding:0 8px}img{width:20px;height:10px}"
                                "pre{white-space:pre-line}"};
    for (const std::string dir : {"ltr", "rtl"}) {
        const auto width = [&](const std::string& body) {
            float left = 1e6f, right = 0;
            const auto scene = layout("<div dir='" + dir + "'>" + body + "</div>");
            for (const auto& c : scene.commands)
                if (c.kind == CommandKind::Fill && c.color == red) {
                    left = std::min(left, c.box.x);
                    right = std::max(right, c.box.x + c.box.width);
                }
            return right - left;
        };
        const float want = width("<p><span class='f'>b</span></p>");
        for (const std::string box : {"b ", " b", " b ", "<i>b</i> ", " <i> b</i>"}) {
            const auto framed = "<span class='f'>" + box + "</span>";
            assert(near(width("<p>a " + framed + "</p>"), want, 1));
            assert(near(width("<p>a " + framed + "<br/>c</p>"), want, 1));
            assert(near(width("<pre>a " + framed + "\nc</pre>"), want, 1));
        }
        assert(near(width("<p>a <span class='f'> <img src='i'/></span> c</p>"), 40, 1));
        assert(width("<p>a <span class='f'> </span>c</p>") < 0);
    }
    // A picture stands inside of the padding.
    const auto scene = layout("<p>a <span class='f'> <img src='i'/></span> c</p>");
    const auto image = std::ranges::find(scene.commands, CommandKind::Image, &Command::kind);
    assert(image != scene.commands.end() && near(image->box.x, fill(scene, red).x + 10, 1));
}

// The line of the text around an empty box goes through it, in either direction.
void lines_through_empty_boxes(const FontResolver& fonts) {
    const Surface layout{fonts, "u{text-decoration:underline solid #f00}.e{margin:0 5px;padding:0 7px;border:2px solid #888}"};
    for (const std::string dir : {"ltr", "rtl"})
        for (const std::string inner : {"<span class='e'></span>", "<span class='e'><b class='e'></b></span>"}) {
            const auto scene = layout("<div dir='" + dir + "'><u>A" + inner + "B</u></div>");
            const auto a = text(scene, "A").box, b = text(scene, "B").box;
            float covered = 0;
            for (const auto& c : scene.commands)
                if (c.kind == CommandKind::TextDecoration) covered += c.box.width;
            assert(near(covered, std::max(a.x + a.width, b.x + b.width) - std::min(a.x, b.x), 1));
        }
}

// A tab among text from right to left is a space like any other.
void tabs_from_right_to_left(const FontResolver& fonts) {
    const auto scene = Surface{fonts, ""}("<pre dir='rtl'>A\tB\n\tC</pre>");
    assert(text(scene, "A").box.x > 0 && text(scene, "C").box.x > 0);
}

// Pictures too high for a page with what is around them in their cells
// shrink, and stay beside each other. (A page here is 100 high.)
void tall_pictures_in_cells(const FontResolver& fonts) {
    const auto pictures = [&](const std::string& body, const std::string& css = "") {
        Host host;
        const auto source = "<style>*{margin:0;padding:0}body{font:16px/20px serif}table{border-spacing:0}"
                            "img{width:75px;height:100px}" + css + "</style><body><p>A</p>" + body + "<p>B</p></body>";
        const auto scene = PageCursor(source, "page.xhtml", 200, 100, host, fonts, {}).finish();
        std::vector<Box> found;
        for (const auto& c : scene.commands) if (c.kind == CommandKind::Image) found.push_back(c.box);
        for (const auto& b : found) assert(b.height > 50 && b.height <= 90 && near(b.width / b.height, .75f, .01f));
        return found;
    };
    const std::string cell = "<td><img src='i'/></td>", pad = "td{padding:5px}";
    const std::vector<std::pair<std::string, std::string>> cases{
        {"<table><tr>" + cell + cell + "</tr></table>", pad},
        {"<table><thead><tr><th>H</th><th>I</th></tr></thead><tr>" + cell + cell + "</tr></table>", ""},
        {"<table><tr><td><table><tr>" + cell + cell + "</tr></table></td></tr></table>", pad},
        {"<table><tr>" + cell + cell + "</tr></table>", "img{border:5px solid red}"},
        {"<table><tr><td><div><img src='i'/></div></td><td><div><img src='i'/></div></td></tr></table>", "div{padding:5px}"},
        {"<div id='f'><div><img src='i'/></div><div><img src='i'/></div></div>", "#f{display:flex}#f div{padding:5px}"},
    };
    for (const auto& [body, css] : cases) {
        const auto found = pictures(body, css);
        assert(found.size() == 2 && near(found[0].y, found[1].y) && near(found[0].height, found[1].height));
        assert(found[0].x + found[0].width <= found[1].x);
    }
    // The column is as wide as what is left of its picture.
    const auto found = pictures("<table><tr>" + cell + cell + "</tr></table>", "td{padding:10px}");
    assert(near(found[1].x - found[0].x, found[0].width + 20, 5));
    // One in a frame of its own is as wide in the text as before.
    Host host;
    const auto scene = PageCursor("<style>*{margin:0;padding:0}body{font:16px/20px serif}img{width:75px;height:100px;"
                                  "border:5px solid red}</style><body><p><img src='i'/></p></body>",
                                  "page.xhtml", 90, 400, host, fonts, {}).finish();
    const auto image = std::ranges::find(scene.commands, CommandKind::Image, &Command::kind);
    assert(image != scene.commands.end() && near(image->box.height, 100, .1f));
}

// A link that is itself a box links what is in it.
void links_on_boxes(const FontResolver& fonts) {
    const Surface layout{fonts, "img{width:20px;height:10px}"};
    for (const std::string how : {"position:absolute;left:20px", "float:left", "float:right", "display:inline-block",
                                  "display:flex", "display:table", "display:block"}) {
        for (const std::string inside : {"A", "<p>A</p>", "<img src='i'/>"}) {
            const auto scene = layout("<a href='#x' style='" + how + "'>" + inside + "</a><p>B</p>");
            assert(!scene.links.empty() && std::ranges::all_of(scene.links, [](const auto& l) { return l.href == "#x"; }));
        }
    }
    const auto row = layout("<div style='display:flex'><a href='#x'>A</a><a href='#y'>B</a></div>");
    assert(hits(row, 2, 8) == "#x" && hits(row, 14, 8) == "#y");
}

// All of a link's box can be touched, not only the text in it, also where
// it has no text at all, as over a picture.
void link_boxes(const FontResolver& fonts) {
    const Surface layout{fonts, "a{width:90px;height:40px}"};
    for (const std::string how : {"display:block", "display:inline-block", "float:left", "position:absolute", "display:flex"})
        for (const std::string inside : {"A", ""})
            for (const std::string& body : {std::string("$"), std::string("<div style='position:relative;height:60px'>$</div>"),
                                            std::string("<table><tr><td>$</td></tr></table>"),
                                            std::string("<div style='display:flex'><div>$</div></div>"),
                                            std::string("<div style='float:left'>$</div>")}) {
                // A float or a positioned box in a cell stands in its line.
                const bool cell = body.find("<td") != body.npos || body.find("flex") != body.npos;
                if (cell && how != "display:block" && how != "display:inline-block") continue;
                if (body.find("float") != body.npos && how == "position:absolute") continue;
                auto html = body;
                html.replace(html.find('$'), 1, "<a href='#x' style='" + how + "'>" + inside + "</a>");
                const auto scene = layout(html);
                assert(hits(scene, 85, 30) == "#x" && hits(scene, 120, 30).empty());
                assert(std::ranges::none_of(scene.commands, [](const auto& c) { return c.link; }));
            }
    // The boxes in an inline link are its area, as its own padding is.
    const auto around = layout("<a href='#x'><p style='height:30px'>A</p></a><p>B</p>");
    assert(hits(around, 150, 25) == "#x" && hits(around, 2, 40).empty());
    const auto padded = layout("<p><a href='#x' style='padding:0 20px'>A</a>B</p>");
    assert(hits(padded, 5, 10) == "#x" && hits(padded, 40, 10) == "#x" && hits(padded, 60, 10).empty());
    // What cuts the box cuts its area.
    const auto cut = layout("<div style='height:20px;overflow:hidden'><a href='#x' style='display:block'></a></div>");
    assert(hits(cut, 5, 10) == "#x" && hits(cut, 5, 30).empty());
    // One that nobody sees is no link.
    assert(layout("<a href='#x' style='display:block;visibility:hidden'>A</a><p>B</p>").links.empty());
}

// The frame of an inline box goes around pictures, boxes and formulas on
// every line it is broken into.
void inline_frames(const FontResolver& fonts) {
    const Surface layout{fonts, "span{background:#ff0}i{display:inline-block;width:70px;height:10px}img{width:30px;height:10px}"};
    for (const std::string object : {"<i></i>", "<img src='i'/>"}) {
        const auto scene = layout("<p><span>A<br/>" + object + "<br/>B</span></p>");
        std::vector<Box> lines;
        for (const auto& c : scene.commands) if (c.kind == CommandKind::Fill && c.color == yellow) lines.push_back(c.box);
        assert(lines.size() == 3 && near(lines[1].width, object == "<i></i>" ? 70 : 30));
    }
    // It lies beneath what is in it.
    const auto scene = layout("<p><span><img src='i'/></span></p>");
    const auto kind = [&](CommandKind k) {
        return std::find_if(scene.commands.begin(), scene.commands.end(), [&](const auto& c) { return c.kind == k; });
    };
    assert(kind(CommandKind::Fill) < kind(CommandKind::Image));
}

void space_at_the_end(const FontResolver& fonts) {
    const Surface layout{fonts, ""};
    assert(near(layout("<div style='height:50px;margin-bottom:70px'></div>").height, 120));
    assert(near(layout("<div style='height:50px'><p style='margin-bottom:70px'>A</p></div>").height, 64, 60));
    // The margin of the body collapses with it.
    const Surface framed{fonts, "body{margin-bottom:30px}"};
    assert(near(framed("<div style='height:50px;margin-bottom:70px'></div>").height, 120));
    assert(near(framed("<div style='height:50px;margin-bottom:10px'></div>").height, 80));
}

void word_spacing_on_no_break_space(const FontResolver& fonts) {
    const Surface layout{fonts, "p{word-spacing:40px}"};
    const auto plain = Surface{fonts, ""}("<p>A&#160;B</p>"), spaced = layout("<p>A&#160;B</p>");
    const auto end = [](const Scene& s) {
        float right = 0;
        for (const auto& c : s.commands) if (c.kind == CommandKind::Text) right = std::max(right, c.box.x + c.box.width);
        return right;
    };
    assert(near(end(spaced), end(plain) + 40));
    // It still does not break.
    const auto narrow = layout("<p>CC A&#160;B</p>", 100);
    assert(text(narrow, "A").box.y == text(narrow, "B").box.y && text(narrow, "A").box.y > text(narrow, "CC").box.y);
}

// All shadows of a line lie beneath all its text.
void shadows_beneath_text(const FontResolver& fonts) {
    const auto scene = Surface{fonts, "p{text-shadow:-9px 0 red}"}("<p>A B C</p>");
    std::size_t last_shadow = 0, first_text = scene.commands.size();
    for (std::size_t i = 0; i < scene.commands.size(); ++i) {
        if (scene.commands[i].kind == CommandKind::TextShadow) last_shadow = i;
        if (scene.commands[i].kind == CommandKind::Text) first_text = std::min(first_text, i);
    }
    assert(last_shadow && last_shadow < first_text);
}

// The image of a border may stand out of its box.
void border_image_outset(const FontResolver& fonts) {
    const auto scene = Surface{fonts, ""}(
        "<div style='margin:30px;width:60px;height:40px;border:10px solid;"
        "border-image:url(i) 20 / 8px / 4px 6px stretch'></div>");
    const auto clip = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) {
        return c.kind == CommandKind::Clip;
    });
    assert(clip != scene.commands.end());
    assert(near(clip->box, {24, 26, 92, 68}));
}

} // namespace

// A font that draws Chinese characters for marks and Hebrew letters: the
// text runs from left to right and breaks as the characters it shows.
void encoded_font(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    assert(!bytes.empty());
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const FontResolver fonts = [&](std::uint32_t) { return FontCascade{{face}, {GlyphFont{"Encoded", 0, 400, false, {}}}}; };
    const std::string shown = "\u0300\u0301\u0302\u05d0\u05d1\u08ce";
    const Surface layout{fonts, "p{font-size:20px}"};
    for (const float width : {200.f, 70.f}) {
        const auto scene = layout("<p>" + shown + "</p>", width);
        std::string read;
        float right = 0, y = -1;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text) continue;
            if (c.box.y != y) right = 0, y = c.box.y;
            assert(near(c.box.x, right) && c.box.x + c.box.width <= width);
            for (const auto& run : c.shaped_text->runs) {
                assert(!run.right_to_left);
                for (const auto& g : run.glyphs) assert(near(g.x_advance, 20));
            }
            right = c.box.x + c.box.width;
            read += c.text;
        }
        assert(read == shown);
    }
}

int main(int argc, char** argv) {
    assert(argc == 3);
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    assert(!bytes.empty());
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const FontResolver fonts = [&](std::uint32_t) {
        return FontCascade{{face}, {GlyphFont{"FieldJP", 0, 400, false, {}}}};
    };
    encoded_font(argv[2]);
    repeated_ids(fonts);
    spanning_cells(fonts);
    marked_formula(fonts);
    saved_details(fonts);
    flat_lines(fonts);
    list_markers(fonts);
    clear_borders(fonts);
    whole_words(fonts);
    note_words(fonts);
    cell_box_looks(fonts);
    moved_paths(fonts);
    break_all(fonts);
    full_width_band(fonts);
    padded_address(fonts);
    impossible_margins(fonts);
    narrow_indents(fonts);
    transformed_context(fonts);
    column_tops(fonts);
    right_to_left_boxes(fonts);
    table_beside_float(fonts);
    table_sizes(fonts);
    table_stops(fonts);
    float_stops(fonts);
    flex_alignment(fonts);
    column_boxes(fonts);
    clipping_box_holds_floats(fonts);
    links_on_boxes(fonts);
    link_boxes(fonts);
    float_box_looks(fonts);
    one_stack_everywhere(fonts);
    tall_float(fonts);
    text_after_inline_boxes(fonts);
    tall_pictures_in_cells(fonts);
    collapsed_space_in_boxes(fonts);
    lines_through_empty_boxes(fonts);
    tabs_from_right_to_left(fonts);
    inline_frames(fonts);
    space_at_the_end(fonts);
    word_spacing_on_no_break_space(fonts);
    shadows_beneath_text(fonts);
    border_image_outset(fonts);
}
