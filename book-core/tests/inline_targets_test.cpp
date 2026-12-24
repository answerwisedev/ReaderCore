// M3 A (M0 F6): the layout keeps the ids of inline elements as anchors, so links,
// the table of contents and footnote back-links still find their targets.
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
#include <map>
#include <set>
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

std::string nodeless_text(const Scene& scene) {
    std::string out;
    for (const auto& c : scene.commands)
        if (c.kind == CommandKind::Text && !c.text_node) out += c.text;
    return out;
}

const Box* anchor(const Scene& scene, const std::string& id) {
    for (const auto& a : scene.anchors) if (a.id == id) return &a.bounds;
    return nullptr;
}

// The anchor box is the first painted command of the given word.
void at_word(const Scene& scene, const std::string& id, const std::string& word) {
    const auto* box = anchor(scene, id);
    assert(box);
    for (const auto& c : scene.commands) {
        if (c.kind != CommandKind::Text || !c.text_node) continue;
        for (const auto& n : scene.text_nodes) {
            if (n.id != c.text_node) continue;
            if (n.text.substr(c.source_begin, c.source_end - c.source_begin).find(word) != std::string::npos) {
                if (box->x != c.box.x || box->y != c.box.y) {
                    std::fprintf(stderr, "%s: anchor %g,%g word %g,%g\n", id.c_str(), box->x, box->y, c.box.x, c.box.y);
                    assert(false);
                }
                return;
            }
        }
    }
    assert(false);
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const Fixture test{[&](std::uint32_t) { return FontCascade{{face}, {GlyphFont{"Serif", 0, 400, false, {}}}}; }};

    // XHTML self-closing anchor before a paragraph: it is empty and names
    // the text that follows. In HTML the same tag stays open.
    {
        const auto scene = test.layout("<div><a id='mark'/><p>Text</p></div>");
        at_word(scene, "mark", "Text");
        assert(scene.text_nodes.size() >= 1);
    }
    // A link destination on an inline element. Previously no anchor at all.
    {
        const auto scene = test.layout("<p><a href='#mark'>Go</a> <span id='mark'>Target</span></p>");
        at_word(scene, "mark", "Target");
        assert(scene.links.size() == 1 && scene.links.front().href == "#mark");
    }
    // An empty anchor names the position of the text that follows.
    {
        const auto scene = test.layout("<p>Lead words <a id='x'></a>after them</p>");
        at_word(scene, "x", "after");
    }
    // Ids after the last text of a paragraph, or of the chapter (print page
    // markers in Gutenberg books), anchor on the end of that text.
    {
        const auto scene = test.layout("<p>First words<span id='p1'><a id='page_1'></a></span></p>"
                                       "<p>Last words<span id='p2'><a id='page_2'></a></span></p>");
        at_word(scene, "p1", "words");
        at_word(scene, "page_1", "words");
        // Gutenberg: the marker follows a line break and a newline.
        const auto broken = test.layout("<p><i>Signed.</i><br/>\n<span id='pg'><a id='page_x'></a></span></p>"
                                        "<h2>Next</h2>");
        at_word(broken, "page_x", "Signed");
        const auto* p2 = anchor(scene, "page_2");
        const auto* first = anchor(scene, "p1");
        assert(p2 && anchor(scene, "p2") && first && p2->y > first->y);
    }
    // Nested inline ids and ids inside table cells.
    {
        const auto scene = test.layout("<p><em id='outer'><b id='inner'>Bold</b> rest</em></p>"
                                       "<table><tr><td>Cell <span id='cell'>mark</span></td></tr></table>");
        at_word(scene, "outer", "Bold");
        at_word(scene, "inner", "Bold");
        at_word(scene, "cell", "mark");
    }
    // A target on a later page is anchored on that page.
    {
        std::string body;
        for (int i = 0; i < 40; ++i) body += "<p>Filler paragraph " + std::to_string(i) + "</p>";
        body += "<p>Then <span id='late'>late</span> target</p>";
        const auto scene = test.layout(body, 200);
        const auto* box = anchor(scene, "late");
        assert(box && box->y > 200);
        at_word(scene, "late", "late");
    }
    // Hidden elements keep no anchor; vertical writing keeps them.
    {
        const auto hidden = test.layout("<p><span id='h' style='visibility:hidden'>Hidden</span> shown</p>");
        assert(!anchor(hidden, "h"));
        PageOptions vertical;
        vertical.writing_mode = bookcore::WritingMode::VerticalRl;
        const auto scene = test.layout("<p>縦 <span id='v'>target</span></p>", 400, vertical);
        at_word(scene, "v", "target");
    }
    // M3 A (F4): hgroup is a block container, as in the HTML UA style sheet.
    {
        const auto scene = test.layout("<section><hgroup id='hg'><h2>Chapter</h2><p>Subtitle</p></hgroup>"
                                       "<p>Body</p></section>");
        assert(anchor(scene, "hg"));
        float chapter = -1, subtitle = -1;
        for (const auto& c : scene.commands)
            for (const auto& n : scene.text_nodes)
                if (c.kind == CommandKind::Text && n.id == c.text_node) {
                    if (n.text == "Chapter") chapter = c.box.y;
                    if (n.text == "Subtitle") subtitle = c.box.y;
                }
        assert(chapter >= 0 && subtitle > chapter);
    }
    // Diagnostic contract: the four M0 silent degradations (cases 16-19)
    // are now reported as approximations naming the property.
    {
        const auto warns = [&](const std::string& body, const std::string& word) {
            const auto scene = test.layout(body);
            for (const auto& w : scene.warnings)
                if (w.find(word) != std::string::npos) {
                    const auto d = bookcore::html::classify_warning(w);
                    assert(d.code == bookcore::html::DiagnosticCode::StyleApproximated);
                    return true;
                }
            return false;
        };
        // Flex rows follow the flexbox sizes, margins and justification; a
        // wrapping one breaks between its items.
        {
            const auto box = [](const Scene& s, std::string_view text) {
                const auto it = std::ranges::find_if(s.commands, [&](const Command& c) {
                    return c.kind == CommandKind::Text && c.text == text; });
                assert(it != s.commands.end());
                return it->box;
            };
            const auto near = [](float a, float b) { return std::abs(a - b) < .1f; };
            const auto wrapped = test.layout("<div style='display:flex;flex-wrap:wrap'><div style='width:60%'>Alpha</div>"
                                             "<div style='width:60%'>Beta</div></div>");
            assert(wrapped.warnings.empty() && box(wrapped, "Beta").y > box(wrapped, "Alpha").y);
            assert(near(box(wrapped, "Beta").x, box(wrapped, "Alpha").x));
            const auto spread = test.layout("<div style='display:flex;justify-content:space-between'>"
                                            "<div>Alpha</div><div>Beta</div></div>");
            const auto last = box(spread, "Beta");
            assert(near(last.x + last.width, spread.width - box(spread, "Alpha").x));
            const auto grown = test.layout("<div style='display:flex'><div style='flex:1'>Alpha</div>"
                                           "<div style='flex:2;margin-left:30px'>Beta</div>End</div>");
            const auto start = box(grown, "Alpha").x, room = grown.width - 2 * start - 30 - box(grown, "End").width;
            assert(near(box(grown, "Beta").x, start + room / 3 + 30));
            assert(near(box(grown, "End").y, box(grown, "Alpha").y));
        }
        // A note's text may sit in the icon that opens it, and what a host
        // plays keeps its place in lines and cells alike.
        {
            const auto notes = test.layout("<p>One<a class='duokan-footnote'><img src='dot.png' alt='Its text'/></a>"
                                           "<a class='duokan-footnote' href='#n'><img src='dot.png' alt='no'/></a></p>"
                                           "<ol><li id='n' class='duokan-footnote-item'>Kept</li></ol>");
            assert(notes.links.size() == 2 && notes.links[0].footnote && notes.links[1].footnote);
            assert(notes.links[0].href == "#bookcore-inline-note-1" && notes.links[1].href == "#n");
            const auto carried = std::ranges::find(notes.anchors, "bookcore-inline-note-1", &ElementAnchor::id);
            assert(carried != notes.anchors.end() && carried->footnote_text == "Its text");
            const auto kept = std::ranges::find(notes.anchors, "n", &ElementAnchor::id);
            assert(kept != notes.anchors.end() && kept->footnote && kept->footnote_text == "Kept");
            const std::string player = "<audio controls='' src='a.mp3'></audio>";
            const auto placeholder = "<audio class='duokan-audio' placeholder='p.png' src='a.mp3'></audio>";
            const auto audio = test.layout("<p>" + std::string(placeholder) + player + "</p>");
            assert(audio.media_regions.size() == 1 && audio.media_regions[0].controls);
            assert(audio.media_regions[0].source == "a.mp3" && audio.media_regions[0].bounds.height == 54);
            const auto cell = test.layout("<table style='width:100%'><tr><td>" + player +
                                          "</td></tr></table><div style='float:left'><p>" + player + "</p></div>");
            assert(cell.media_regions.size() == 2);
            const auto linked = test.layout("<a href='#x'><div><p>Whole</p><p><span style='display:inline-block'>"
                                            "Block</span></p></div></a>");
            // The box in the link, the two lines of text and the box in it.
            assert(linked.links.size() >= 3 && std::ranges::all_of(linked.links, [](const auto& l) { return l.href == "#x"; }));
        }
        // A sized inline-block is an atomic box (M3 A): its width, border
        // and padding are applied, its content wraps inside it, and the
        // following text continues after it on its baseline.
        {
            const auto scene = test.layout("<p><span id='ib' style='display:inline-block;width:120px;"
                                           "border:3px solid #f00;padding:2px;background:#0f0'>Alpha "
                                           "beta gamma delta</span>Beta</p>");
            assert(scene.warnings.empty());
            const auto fill = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xff00ff00;
            });
            assert(fill != scene.commands.end() && fill->box.x == 0 && fill->box.width == 130);
            const auto red = std::ranges::count_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffff0000;
            });
            assert(red == 4);
            const auto word = [&](std::string_view w) {
                const auto it = std::ranges::find_if(scene.commands, [&](const auto& c) {
                    return c.kind == CommandKind::Text && c.text.starts_with(w);
                });
                assert(it != scene.commands.end());
                return *it;
            };
            const auto alpha = word("Alpha"), delta = word("delta"), beta = word("Beta");
            assert(alpha.box.x == 5 && delta.box.y > alpha.box.y);           // wrapped inside
            assert(beta.box.x >= 130 && std::abs(beta.box.y - delta.box.y) < 0.01f);  // last-line baseline
            assert(fill->box.height > delta.box.y + delta.box.height - fill->box.y);
            const auto* box = anchor(scene, "ib");
            assert(box && box->width == 130);
        }
        // Shrink-to-fit width and a link inside the box.
        {
            const auto scene = test.layout("<p>Go <span style='display:inline-block;border:1px solid'>"
                                           "<a href='#x'>here</a></span> now</p><p id='x'>X</p>");
            assert(scene.warnings.empty() && scene.links.size() == 1);
            const auto here = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("here");
            });
            const auto now = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("now");
            });
            assert(std::abs(here->box.y - now->box.y) < 0.01f && now->box.x > here->box.x + here->box.width);
            assert(now->box.x - (here->box.x + here->box.width) < 12);
        }
        // An inline-block too wide for the line moves to the next line.
        {
            const auto scene = test.layout("<p>Words before <span style='display:inline-block;width:250px;"
                                           "padding:1px'>Box</span></p>");
            const auto box = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("Box");
            });
            const auto words = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("Words");
            });
            assert(box->box.y > words->box.y && box->box.x == 1);
        }
        // Standard Ebooks' colophon separator: a decorated empty generated
        // block is a short centred rule between the paragraphs.
        {
            const auto scene = test.layout("<section><p>First</p><p>Second</p></section>", 400, {},
                                           "p{margin:0}p + p::before{border-top:1px solid #f00;content:\"\";"
                                           "display:block;margin:auto auto 1em;width:25%}");
            assert(scene.warnings.empty());
            const auto rule = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffff0000;
            });
            const auto first = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("First");
            });
            const auto second = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("Second");
            });
            assert(rule != scene.commands.end() && rule->box.height == 1);
            assert(std::abs(rule->box.width - 75) < 0.01f && rule->box.x == 113);
            assert(rule->box.y >= first->box.y + first->box.height - 1 && rule->box.y < second->box.y);
            assert(second->box.y - rule->box.y >= 16);
        }
        // A table whose cells are all blocks (Standard Ebooks' drama tables
        // on small screens) is laid out as a stack of blocks.
        {
            const std::string css = "table{border-collapse:collapse;width:100%;margin:1em auto}"
                                    "td{display:block;padding:0;width:100%}td.p{margin-top:1.5em}"
                                    "td.p::after{content:' (Together.)'}";
            const auto scene = test.layout("<table><tbody><tr><td class='p'>Bloom</td><td><p>Speech one.</p>"
                                           "<p>Speech two.</p></td></tr><tr><td class='p'>Stephen</td>"
                                           "<td>Reply</td></tr></tbody></table>", 400, {}, css);
            assert(scene.warnings.empty());
            float last = -1;
            for (const auto* w : {"Bloom", "Speech", "two.", "Stephen", "Reply"}) {
                const auto it = std::ranges::find_if(scene.commands, [&](const auto& c) {
                    return c.kind == CommandKind::Text && c.text.starts_with(w);
                });
                assert(it != scene.commands.end() && it->box.y > last && (it->box.x == 0 || std::string(w) == "two."));
                last = it->box.y;
            }
            assert(std::ranges::any_of(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.find("Together") != std::string::npos;
            }));
            // Decorated or real tables keep the grid layout.
            const auto grid = test.layout("<table><tr><td>A</td><td>B</td></tr></table>");
            const auto a = std::ranges::find_if(grid.commands, [](const auto& c) { return c.text == "A"; });
            const auto b = std::ranges::find_if(grid.commands, [](const auto& c) { return c.text == "B"; });
            assert(std::abs(a->box.y - b->box.y) < 0.01f && b->box.x > a->box.x);
        }
        // A <table> restyled as a block keeps its grid in an anonymous,
        // auto-width table placed at the block's margin.
        {
            const auto scene = test.layout("<table><tbody><tr><td>Bread</td><td>1</td></tr>"
                                           "<tr><td>Milk</td><td>2</td></tr></tbody></table>", 400, {},
                                           "table{display:block;width:100%;margin:1em;border-spacing:0}td{padding:0}");
            assert(scene.warnings.empty());
            const auto find = [&](std::string_view w) {
                return *std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == w; });
            };
            const auto bread = find("Bread"), one = find("1"), milk = find("Milk");
            assert(bread.box.x == 16 && milk.box.x == 16 && std::abs(one.box.y - bread.box.y) < 0.01f);
            // Like every auto-width table, it fills the line.
            assert(one.box.x >= bread.box.x + bread.box.width && one.box.x + one.box.width <= 284.01f);
        }
        // A decorated container inside a table cell is painted per line:
        // its background and side rules cover every line strip, the top
        // and bottom rules only its first and last.
        {
            const std::string css = "td{padding:0}div.box{background:#0f0;border:2px solid #f00;padding:4px}"
                                    "p{margin:0}";
            const auto scene = test.layout("<table><tr><td><div id='bx' class='box'><p>One</p><p>Two</p></div>"
                                           "</td></tr></table>", 400, {}, css);
            assert(scene.warnings.empty());
            const auto color = [&](std::uint32_t c) {
                return std::ranges::count_if(scene.commands, [&](const auto& x) {
                    return x.kind == CommandKind::Fill && x.color == c;
                });
            };
            assert(color(0xff00ff00) == 2);  // one strip per line
            assert(color(0xffff0000) == 2 + 2 * 2);  // top, bottom, two sides per line
            const auto one = std::ranges::find_if(scene.commands, [](const auto& c) { return c.text == "One"; });
            const auto green = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xff00ff00;
            });
            assert(green < one && one->box.x == green->box.x + 6 && one->box.y >= green->box.y + 6);
            const auto* box = anchor(scene, "bx");
            assert(box && std::abs(box->y - green->box.y) < 0.01f);
        }
        // Inline images in floated text and in figure captions.
        {
            const auto scene = test.layout("<p style='float:left;width:120px'>Icon <img src='dot.png' width='8' "
                                           "height='8'/> here</p><p>Body text beside the float.</p>"
                                           "<figure><img src='tile.png' width='40' height='20'/><figcaption>See "
                                           "<img src='dot.png' width='8' height='8'/> mark</figcaption></figure>");
            assert(scene.warnings.empty());
            const auto dots = std::ranges::count_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Image && c.text == "dot.png";
            });
            assert(dots == 2);
            const auto icon = std::ranges::find_if(scene.commands, [](const auto& c) { return c.text.starts_with("Icon"); });
            const auto dot = std::ranges::find_if(scene.commands, [](const auto& c) { return c.text == "dot.png"; });
            assert(dot->box.x > icon->box.x + icon->box.width && dot->box.x < 120);
        }
        // position:relative: without offsets it is static; an inline box
        // shifted in the block direction is painted shifted, laid out in
        // place; its link follows the painted text.
        {
            const auto plain = test.layout("<p>Note<a href='#n'>1</a> after</p><p id='n'>N</p>");
            const auto moved = test.layout("<p>Note<a href='#n' style='position:relative;top:-6px'>1</a> after</p>"
                                           "<p id='n'>N</p>");
            const auto still = test.layout("<p>Note<sup style='position:relative'>1</sup> after</p>");
            assert(moved.warnings.empty() && still.warnings.empty());
            const auto at = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            assert(std::abs(at(moved, "1").y - (at(plain, "1").y - 6)) < 0.01f);
            assert(at(moved, "1").x == at(plain, "1").x && at(moved, "after").y == at(plain, "after").y);
            assert(std::abs(moved.links.front().bounds.y - plain.links.front().bounds.y + 6) < 0.01f);
            // Along the line too: neighbours stay, its background moves along.
            const auto beside = test.layout("<p>A <span style='background:#00ff00'>B</span> C</p>");
            const auto slid = test.layout("<p>A <span style='position:relative;left:4px;background:#00ff00'>B</span> C</p>");
            const auto ground = [](const Scene& s) {
                return std::ranges::find(s.commands, CommandKind::Fill, &Command::kind)->box;
            };
            assert(slid.warnings.empty() && at(slid, "B").x == at(beside, "B").x + 4 && at(slid, "C").x == at(beside, "C").x);
            assert(ground(slid).x == ground(beside).x + 4 && ground(slid).width == ground(beside).width);
            // A percentage of a height that follows the content is automatic.
            assert(at(test.layout("<p style='position:relative;top:10%'>A</p>"), "A").y == at(test.layout("<p>A</p>"), "A").y);
            assert(at(test.layout("<div style='height:80px'><p style='position:relative;top:10%'>A</p></div>"), "A").y ==
                   at(test.layout("<p>A</p>"), "A").y + 8);
            // M3 B (M0 case 01): a block-level box is painted shifted as a
            // whole, through nested boxes, with its link; layout is unchanged.
            const auto base = test.layout("<p>Lead</p><div><p style='background:#00ff00'>A <a href='#n'>B</a></p></div>"
                                          "<p>After</p><p id='n'>N</p>");
            const auto shifted = test.layout("<p>Lead</p><div style='position:relative;left:10px;top:4px'>"
                                             "<p style='position:relative;right:3px;background:#00ff00'>A <a href='#n'>B</a>"
                                             "</p></div><p>After</p><p id='n'>N</p>");
            assert(shifted.warnings.empty());
            assert(at(shifted, "A").x == at(base, "A").x + 7 && at(shifted, "A").y == at(base, "A").y + 4);
            assert(at(shifted, "Lead").x == at(base, "Lead").x && at(shifted, "After").y == at(base, "After").y);
            const auto fill = [](const Scene& s) {
                return std::ranges::find_if(s.commands, [](const auto& c) {
                    return c.kind == CommandKind::Fill && c.color == 0xff00ff00;
                })->box;
            };
            assert(fill(shifted).x == fill(base).x + 7 && fill(shifted).y == fill(base).y + 4);
            assert(shifted.links.front().bounds.x == base.links.front().bounds.x + 7);
            const auto shadow = [](const Scene& s) {
                return std::ranges::find_if(s.commands, [](const auto& c) { return c.kind == CommandKind::BoxShadow; })->box;
            };
            const auto still_box = test.layout("<p style='box-shadow:0 0 4px #000'>S</p>");
            const auto moved_box = test.layout("<p style='position:relative;left:5px;top:3px;box-shadow:0 0 4px #000'>S</p>");
            assert(shadow(moved_box).x == shadow(still_box).x + 5 && shadow(moved_box).y == shadow(still_box).y + 3);
        }
        // HTML comments paint nothing, anywhere (previously any comment
        // rejected the chapter as an unnamed inline element).
        {
            const auto scene = test.layout("<div><p>A<!-- c -->B</p><!-- between --><p>C</p></div>"
                                           "<table><tr><!-- r --><td>D<!-- d --></td></tr></table>");
            assert(scene.warnings.empty());
            for (const auto* w : {"A", "B", "C", "D"})
                assert(std::ranges::any_of(scene.commands, [&](const auto& c) { return c.text.starts_with(w); }));
        }
        // Endnotes nested in a list (Standard Ebooks) are laid out in place
        // with their numbers; their anchors carry the note text.
        {
            const auto scene = test.layout("<section epub:type='endnotes'><h2>Endnotes</h2><ol>"
                                           "<li id='note-1' epub:type='endnote footnote'><p>First note.</p></li>"
                                           "<li id='note-2' epub:type='endnote footnote'><p>Second note.</p>"
                                           "<p>More.</p></li></ol></section>");
            assert(scene.warnings.empty());
            const auto* one = anchor(scene, "note-1");
            assert(one);
            const auto found = std::ranges::find_if(scene.anchors, [](const auto& a) { return a.id == "note-2"; });
            assert(found->footnote && found->footnote_text.find("Second note.") != std::string::npos &&
                   found->footnote_text.find("More.") != std::string::npos);
            assert(std::ranges::any_of(scene.commands, [](const auto& c) { return c.text.starts_with("2."); }));
        }
        // A figure that is not one image unit is an ordinary block container.
        {
            const auto scene = test.layout("<figure><p>Lead one.</p><p>Lead two.</p><img src='tile.png' width='40' "
                                           "height='20'/><figcaption>Cap</figcaption></figure><p>After</p>");
            assert(scene.warnings.empty());
            const auto y = [&](std::string_view w) {
                return std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text.starts_with(w); })->box.y;
            };
            assert(y("one.") < y("two.") && y("two.") < y("tile.png") && y("tile.png") < y("Cap") &&
                   y("Cap") < y("After"));
        }
        // An inline image that cannot be read paints nothing, with a resource
        // diagnostic (previously the whole chapter failed).
        {
            const auto scene = test.layout("<p>A <img src='nope.png'/> B</p>");
            assert(scene.warnings.size() == 1 && scene.warnings[0].find("Missing image: nope.png") != std::string::npos);
            assert(bookcore::html::classify_warning(scene.warnings[0]).code ==
                   bookcore::html::DiagnosticCode::ResourceUnavailable);
            assert(std::ranges::none_of(scene.commands, [](const auto& c) { return c.kind == CommandKind::Image; }));
        }
        // Audio and video are replaced inline boxes painted as
        // placeholder controls; audio without controls takes no height.
        {
            const auto scene = test.layout("<div>A <audio id='au' controls='controls' style='width:150px' src='a.mp3'></audio> B</div>"
                                           "<p>C <audio style='width:100px' src='b.mp3'></audio> D</p>"
                                           "<p><video id='vi' controls='' style='width:200px'></video></p>"
                                           "<p><video id='po' poster='tile.png'>Fallback</video></p>");
            assert(scene.warnings.empty());
            const auto* au = anchor(scene, "au");
            const auto* vi = anchor(scene, "vi");
            assert(au && au->width == 150 && au->height == 27);
            assert(vi && vi->width == 200 && vi->height == 100);
            const auto fills = [&](std::uint32_t color) {
                return std::ranges::count_if(scene.commands,
                                             [&](const auto& c) { return c.kind == CommandKind::Fill && c.color == color; });
            };
            assert(fills(0xfff1f3f4) == 1 && fills(0xff101010) == 2 && fills(0xb3000000) == 1);
            // A poster keeps width 300 at its own ratio and is stretched over
            // the box; the fallback content is not painted.
            const auto* po = anchor(scene, "po");
            assert(po && po->width == 300 && po->height == 150);
            assert(std::ranges::any_of(scene.commands, [&](const auto& c) {
                return c.kind == CommandKind::Image && c.text == "tile.png" && c.box == *po;
            }));
            assert(std::ranges::none_of(scene.commands, [](const auto& c) { return c.text == "Fallback"; }));
            // Wider than the line, a media box scales down like an image.
            const auto narrow = test.layout("<p style='margin:0 60px'><audio id='wide' controls=''></audio></p>");
            const auto* wide = anchor(narrow, "wide");
            assert(wide && wide->width == 180 && std::abs(wide->height - 54 * 180 / 300.f) < 0.01f);
            assert(std::ranges::count_if(scene.commands, [](const auto& c) { return c.kind == CommandKind::Ellipse; }) == 2);
            const auto text = [&](std::string_view w) {
                return *std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == w; });
            };
            // Baseline at the bottom of the replaced box.
            assert(std::abs(text("A").text_baseline - (au->y + au->height)) < 0.5f);
            assert(text("D").box.x - text("C").box.x > 100 && text("D").box.y == text("C").box.y);
        }
        // A page-sized inline picture plus its strut is taller than an empty
        // page: the line overflows that page, with a diagnostic,
        // instead of failing the chapter (F3). Later content continues.
        {
            const auto scene = test.layout("<p>Before</p><p style='padding:30px 0'>Big <img src='tile.png' style='width:40px;height:400px'/> pic</p>"
                                           "<p>After</p>");
            assert(std::ranges::any_of(scene.warnings, [](const auto& w) { return w.find("overflows") != std::string::npos; }));
            const auto image = std::ranges::find_if(scene.commands, [](const auto& c) { return c.kind == CommandKind::Image; });
            const auto after = std::ranges::find_if(scene.commands, [](const auto& c) { return c.text == "After"; });
            assert(image != scene.commands.end() && after != scene.commands.end());
            // The picture has an empty page to itself; what follows starts
            // on the next page. The overflow is clipped with its page.
            const auto page_of = [](float y) { return std::floor(y / 400); };
            assert(image->box.height > 360 && page_of(after->box.y) == page_of(image->box.y) + 1);
            assert(page_of(std::ranges::find_if(scene.commands, [](const auto& c) { return c.text == "Before"; })->box.y) <
                   page_of(image->box.y));
        }
        // An enclosing box's border image is painted once per column over
        // the box's whole extent there, not once per child paragraph, so a
        // stretched side keeps one scale. Split across pages, it says so.
        {
            const std::string css = "div{border:10px solid transparent;border-image:url(tile.png) 5 stretch}";
            const auto one = test.layout("<div><p>One</p><p>Two</p><p>Three</p></div>", 400, {}, css);
            assert(one.warnings.empty());
            const auto left = [](const Scene& s) {
                std::vector<Box> out;
                for (const auto& c : s.commands)
                    if (c.kind == CommandKind::ImageSlice && c.box.x < 10 && c.box.width == 10 && c.box.height > 10)
                        out.push_back(c.box);
                return out;
            };
            const auto sides = left(one);
            assert(sides.size() == 1);
            const auto three = std::ranges::find_if(one.commands, [](const auto& c) { return c.text == "Three"; });
            assert(sides[0].y + sides[0].height >= three->box.y + three->box.height);
            std::string many = "<div>";
            for (int i = 0; i < 40; ++i) many += "<p>Para " + std::to_string(i) + "</p>";
            const auto split = test.layout(many + "</div>", 200, {}, css);
            assert(std::ranges::any_of(split.warnings, [](const auto& w) { return w.find("border image of a box split") != std::string::npos; }));
            assert(left(split).size() == split.fragmentation_breaks.size() - 1);
        }
        // Outer image shadows are painted beneath the image with
        // geometry; an inset shadow, or one on a plain box, stays diagnosed.
        {
            const auto scene = test.layout("<p>A <img src='tile.png' style='box-shadow:3px 4px 5px #808080'/> B</p>"
                                           "<p><img src='tile.png' style='width:200px;height:100px;"
                                           "box-shadow:0 0 6px red, 2px 2px 0 blue'/></p>");
            assert(scene.warnings.empty());
            std::vector<std::size_t> shadows, images;
            for (std::size_t i = 0; i < scene.commands.size(); ++i) {
                if (scene.commands[i].kind == CommandKind::BoxShadow) shadows.push_back(i);
                if (scene.commands[i].kind == CommandKind::Image) images.push_back(i);
            }
            assert(shadows.size() == 3 && images.size() == 2 && shadows[0] < images[0] &&
                   images[0] < shadows[1] && shadows[2] < images[1]);
            const auto& s = scene.commands[shadows[0]];
            assert(s.color == 0xff808080 && s.blur_radius == 5 && scene.commands[shadows[0] - 1].kind == CommandKind::ClipPath);
            // Back to front: the last listed shadow is painted first.
            assert(scene.commands[shadows[1]].color == 0xff0000ff && scene.commands[shadows[2]].color == 0xffff0000);
            const auto inset = test.layout("<p><img src='tile.png' style='box-shadow:inset 0 0 4px red'/></p>"
                                           "<div style='box-shadow:inset 0 0 4px red'>Box</div>");
            assert(std::ranges::count_if(inset.warnings, [](const auto& w) { return w.find("box-shadow") != std::string::npos; }) == 1);
            // Painted for boxes, not over pictures.
            assert(std::ranges::count(inset.commands, CommandKind::BoxShadow, &Command::kind) == 1);
        }
        // Outer shadows of main-story boxes: one shadow per box and column,
        // over the union of its children, beneath its background. A box
        // split across pages shows its shadow cut at each page edge.
        {
            const auto scene = test.layout("<p>Lead</p><div style='box-shadow:2px 3px 4px #0000ff;background:#eeeeee'>"
                                           "<p>One</p><p>Two</p></div><p>After</p>");
            assert(scene.warnings.empty());
            std::vector<std::size_t> shadows, fills;
            for (std::size_t i = 0; i < scene.commands.size(); ++i) {
                if (scene.commands[i].kind == CommandKind::BoxShadow) shadows.push_back(i);
                if (scene.commands[i].kind == CommandKind::Fill && scene.commands[i].color == 0xffeeeeee) fills.push_back(i);
            }
            assert(shadows.size() == 1 && fills.size() == 1 && shadows[0] < fills[0]);
            const auto& s = scene.commands[shadows[0]];
            const auto& first = scene.commands[fills[0]].box;
            const auto& last = scene.commands[fills[0]].box;
            // The shadow's box is the blurred extent: offset (2, 3), blur 4.
            assert(s.color == 0xff0000ff && s.box.y == first.y + 3 - 8 &&
                   s.box.y + s.box.height == last.y + last.height + 3 + 8 && s.box.x == first.x + 2 - 8);
            const auto text = [&](std::string_view w) {
                return std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == w; }) - scene.commands.begin();
            };
            assert(static_cast<std::ptrdiff_t>(shadows[0]) < text("Lead") && static_cast<std::ptrdiff_t>(fills[0]) < text("Lead"));
            std::string body = "<div style='box-shadow:0 0 6px #ff0000'>";
            for (int i = 0; i < 12; ++i) body += "<p>Shadowed paragraph " + std::to_string(i) + "</p>";
            const auto split = test.layout(body + "</div>", 140);
            assert(split.warnings.empty() && split.column_fragments.size() >= 2);
            std::size_t painted = 0, clips = 0;
            for (const auto& c : split.commands) {
                painted += c.kind == CommandKind::BoxShadow;
                clips += (c.kind == CommandKind::Clip || c.kind == CommandKind::ClipPath) && !c.text_node;
            }
            assert(painted == split.column_fragments.size() && clips >= 2 * painted);
        }
        // Rounded backgrounds of main-story boxes: the opening strip takes
        // the top corners and the closing strip the bottom ones, through a
        // rounded clip around the fill. Borders keep the diagnostic.
        {
            const auto scene = test.layout("<div style='background:#eee;border-radius:8px'><p>One</p><p>Two</p></div>"
                                           "<p style='background:#ddd;border-radius:6px 0'>Own</p>");
            assert(scene.warnings.empty());
            std::vector<const Command*> paths;
            for (const auto& c : scene.commands) if (c.kind == CommandKind::ClipPath) paths.push_back(&c);
            assert(paths.size() == 2);  // one per box
            const auto fill_after = [&](const Command* c) {
                const auto i = static_cast<std::size_t>(c - scene.commands.data());
                return scene.commands[i + 1].kind == CommandKind::Fill && scene.commands[i + 2].kind == CommandKind::Restore;
            };
            assert(std::ranges::all_of(paths, fill_after));
            const auto bordered = test.layout("<div style='background:#eee;border:1px solid;border-radius:8px'>X</div>");
            assert(bordered.warnings.empty());
        }
        // A details element shows its summary on a line of its own and its
        // content (open or not, without a marker); an object shows its fallback.
        {
            const auto scene = test.layout("<details><summary>Alpha</summary> tail<p>Beta</p></details>"
                                           "<p>x <object data='a.svg' type='image/svg+xml'>Fallback</object> y</p>");
            assert(scene.warnings.empty());
            const auto at = [&](std::string_view w) {
                return std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            assert(at("tail").y > at("Alpha").y && at("Beta").y > at("tail").y);
            assert(at("Fallback").y == at("x").y && at("y").x > at("Fallback").x);
        }
        // The chapter start is not a page break: the first block keeps its
        // top margin, collapsed with the body's when nothing separates them,
        // as in CSS. Margins at later page tops are still truncated.
        {
            const auto y = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; })->box.y;
            };
            const auto top = test.layout("<h1>Title</h1><p>Body</p>", 400, {}, "h1{margin:40px 0 0;font:16px/20px serif}");
            const auto collapsed = test.layout("<h1>Title</h1>", 400, {}, "body{margin-top:50px}h1{margin:40px 0 0;font:16px/20px serif}");
            const auto padded = test.layout("<h1>Title</h1>", 400, {},
                                            "body{margin-top:50px;padding-top:1px}h1{margin:40px 0 0;font:16px/20px serif}");
            assert(y(collapsed, "Title") - y(top, "Title") == 10 && y(padded, "Title") - y(top, "Title") == 51);
            const auto paged = test.layout("<h1>Title</h1><h1 style='break-before:page'>Next</h1>", 400, {},
                                           "h1{margin:40px 0 0;font:16px/20px serif}");
            assert(paged.column_fragments.size() == 2 && y(paged, "Next") - 400 == y(top, "Title") - 40);
            // A leading float starts with the body's content, after the
            // collapsed margin of the first in-flow block.
            const auto floated = test.layout("<div style='float:left;width:80px'>Side</div><h1>Title</h1>", 400, {},
                                             "h1{margin:40px 0 0;font:16px/20px serif}");
            assert(y(floated, "Side") == y(floated, "Title") && y(floated, "Title") == y(top, "Title"));
        }
        // M3 D (M0 cases 02, 03): absolute and fixed boxes take no space and
        // paint above the content: against the page, the positioned parent's
        // padding box, or at their static position; links move with them.
        {
            const auto at = [](const Scene& s, std::string_view w) {
                const auto it = std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; });
                assert(it != s.commands.end());
                return it->box;
            };
            const auto index = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; }) - s.commands.begin();
            };
            const std::string css = "p{margin:0}";
            const auto plain = test.layout("<p>Body</p><p>Next</p>", 400, {}, css);
            const auto page = test.layout("<p style='position:absolute;top:30px;left:40px'>Badge</p><p>Body</p>"
                                          "<p style='position:fixed;bottom:10px;right:20px'><a href='#x'>Pin</a></p><p>Next</p>",
                                          400, {}, css);
            assert(page.warnings.empty());
            assert(at(page, "Body").y == at(plain, "Body").y && at(page, "Next").y == at(plain, "Next").y);
            assert(at(page, "Badge").x == 40 && at(page, "Badge").y > 30 && at(page, "Badge").y < 40);
            assert(index(page, "Badge") > index(page, "Next"));
            const auto pin = at(page, "Pin");
            assert(std::abs(pin.x + pin.width - 280) < 1 && pin.y > 350 && pin.y < 390);
            assert(page.links.size() == 1 && page.links.front().bounds.x == pin.x);

            const auto boxed = test.layout("<p>Lead</p><div style='position:relative;margin-left:20px;padding:5px;"
                                           "border:2px solid #000'><p>In</p><div style='position:absolute;left:3px;top:4px;"
                                           "background:#ccc'>Abs</div><div style='position:absolute;right:0;top:0'>Corner</div>"
                                           "<p>Next</p></div>", 400, {}, css);
            assert(boxed.warnings.empty());
            const auto in = at(boxed, "In"), abs = at(boxed, "Abs"), corner = at(boxed, "Corner");
            // The padding box starts 5px before the content box.
            assert(abs.x == in.x - 5 + 3 && abs.y == in.y - 5 + 4);
            assert(corner.y == in.y - 5 && std::abs(corner.x + corner.width - (300 - 2)) < 1);
            assert(std::ranges::any_of(boxed.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffcccccc;
            }));
            const auto stat = test.layout("<p>One</p><div style='position:absolute;width:80px'>Static</div><p>Two</p>", 400, {}, css);
            assert(at(stat, "Static").y == at(stat, "Two").y && at(stat, "Static").x == at(stat, "Two").x);

            // A bottom offset is resolved at the parent's last in-flow block,
            // whether the box comes before or after it in the source.
            const std::string frame = "position:relative;border:3px solid #000;padding:6px";
            const auto low = test.layout("<div style='" + frame + "'><p>One</p><p>Two</p><div style='position:absolute;"
                                         "bottom:4px;right:10px'>Foot</div></div><p>After</p>", 400, {}, css);
            const auto early = test.layout("<div style='" + frame + "'><div style='position:absolute;bottom:4px;"
                                           "right:10px'>Foot</div><p>One</p><p>Two</p></div><p>After</p>", 400, {}, css);
            const auto two = at(low, "Two"), foot = at(low, "Foot");
            assert(low.warnings.empty() && foot.y == at(early, "Foot").y && foot.x == at(early, "Foot").x);
            // Line two ends 6px of padding above the padding box's bottom.
            assert(std::abs((foot.y + foot.height) - (two.y + two.height + 6 - 4)) < 4);
            assert(std::abs(foot.x + foot.width - (300 - 3 - 10)) < 1);

            // Nothing is lost past the page's end: a page moves the box up and
            // says so, scrolling grows, a box taller than the page is declined.
            const std::string deep = "<p style='position:absolute;top:500px;left:10px'>Deep</p><p>Body</p>";
            const auto up = test.layout(deep, 300, {}, css);
            assert(up.warnings.size() == 1 && up.warnings.front().find("moved up to fit") != std::string::npos);
            assert(at(up, "Deep").y + at(up, "Deep").height <= 300.01f && at(up, "Deep").y > 250);
            PageOptions scroll;
            scroll.continuous = true;
            const auto down = test.layout(deep, 300, scroll, css);
            assert(down.warnings.empty() && at(down, "Deep").y > 500 &&
                   down.height >= at(down, "Deep").y + at(down, "Deep").height);
            std::string tall = "<div style='position:absolute;top:0'>";
            for (int i = 0; i < 40; ++i) tall += "<p>Row</p>";
            const auto cut = test.layout(tall + "</div><p>Body</p>", 300, {}, css);
            assert(std::ranges::any_of(cut.warnings, [](const auto& w) {
                return w.find("taller than the page is cut") != std::string::npos; }));
            // A page may hold only out-of-flow content (M0 case 03).
            const auto alone = test.layout("<p style='position:fixed;top:20px;left:10px'>Alpha</p>", 300, {}, css);
            assert(alone.column_fragments.size() == 1 && alone.column_fragments.front().used > 0);

            // A positioned replaced element paints itself, at its CSS size even
            // past the page's side; other special content is declined, not lost.
            const auto picture = [](const Scene& s, CommandKind kind) {
                const auto it = std::ranges::find_if(s.commands, [&](const auto& c) { return c.kind == kind; });
                assert(it != s.commands.end());
                return it->box;
            };
            const auto img = test.layout("<img src='a.png' style='position:absolute;left:-20px;top:30px;width:500px;"
                                         "height:60px'/><p>Body</p>", 400, {}, css);
            const auto photo = picture(img, CommandKind::Image);
            assert(photo.x == -20 && photo.y == 30 && photo.width == 500 && photo.height == 60);
            assert(img.warnings.empty() && at(img, "Body").y == at(plain, "Body").y);
            const auto drawing = test.layout("<svg xmlns='http://www.w3.org/2000/svg' width='50' height='40' style='position:"
                                             "absolute;left:10px;top:20px'><rect width='50' height='40'/></svg><p>Body</p>",
                                             400, {}, css);
            assert(picture(drawing, CommandKind::Svg).x == 10 && picture(drawing, CommandKind::Svg).width == 50);
            // A table shrinks to its cells, and its lengths are kept.
            const auto grid = test.layout("<table style='position:absolute;left:30px;top:40px;border-collapse:collapse'>"
                                          "<tr><td id='a' style='width:50px;height:35px;padding:0'></td>"
                                          "<td id='b' style='width:60px;padding:0'>T</td></tr></table><p>B</p>", 400, {}, css);
            assert(grid.warnings.empty() && at(grid, "B").y == at(plain, "Body").y);
            const auto cell = [&](const char* id) {
                return std::ranges::find(grid.anchors, id, &ElementAnchor::id)->bounds;
            };
            assert(cell("a").x == 30 && cell("a").y == 40 && cell("a").width == 50 && cell("a").height == 35);
            assert(cell("b").x == 80 && cell("b").width == 60);
            for (const auto* special : {"<div style='position:absolute;display:flex'><p>F</p></div><p>B</p>"}) {
                const auto scene = test.layout(special, 400, {}, css);
                assert(plain_content(scene) && SceneTextIndex(scene).find_text("B").size() == 1);
            }

            // z-index orders overlapping boxes; a negative one lies below the text.
            const auto stack = test.layout("<p style='position:absolute;top:0;z-index:3'>Top</p><p style='position:absolute;"
                                           "top:0;z-index:-1;background:#ccc'>Under</p><p style='position:absolute;top:0'>Mid</p>"
                                           "<p>Body</p>", 400, {}, css);
            assert(index(stack, "Under") < index(stack, "Body") && index(stack, "Body") < index(stack, "Mid") &&
                   index(stack, "Mid") < index(stack, "Top"));

            // The containing block may be further out, or the paragraph itself.
            const auto outer = test.layout("<div style='position:relative;padding:10px'><div style='margin-left:30px;"
                                           "padding:5px'><p>In</p><p style='position:absolute;left:4px;top:3px'>Abs</p>"
                                           "</div></div>", 400, {}, css);
            assert(outer.warnings.empty() && at(outer, "In").x == 45 && at(outer, "Abs").x == 4 &&
                   at(outer, "Abs").y == at(outer, "In").y - 15 + 3);
            const auto inner = test.layout("<div style='padding:20px'><div style='position:relative;padding:10px'><p>In</p>"
                                           "<div style='position:absolute;left:-5px;top:0'>Abs</div></div></div>", 400, {}, css);
            assert(at(inner, "Abs").x == 15 && at(inner, "Abs").y == at(inner, "In").y - 10);
            const auto inline_box = test.layout("<p style='position:relative;padding:6px'>One <span style='position:absolute;"
                                                "right:0;top:0'>Abs</span>two</p>", 400, {}, css);
            assert(at(inline_box, "two").y == at(inline_box, "One").y && at(inline_box, "Abs").y == at(inline_box, "One").y - 6);
            // A box with nothing in flow keeps its height, border and place.
            const auto empty = test.layout("<p>Lead</p><div style='position:relative;height:100px;border:2px solid #000'>"
                                           "<p style='position:absolute;top:50%;left:0'>Mid</p></div><p>End</p>", 400, {}, css);
            assert(at(empty, "End").y == at(empty, "Lead").y + at(plain, "Next").y - at(plain, "Body").y + 104 &&
                   std::abs(at(empty, "Mid").y - (at(plain, "Next").y + 52)) < .01f);

            // A definite height reserves its space below shorter content; a
            // decorated box is painted over all of it. Taller content grows.
            const auto sized = test.layout("<div style='min-height:150px;padding:10px'><p>In</p></div><p>End</p>", 400, {}, css);
            assert(sized.warnings.empty() && std::abs(at(sized, "End").y - (at(plain, "Body").y + 170)) < .01f);
            const auto line = test.layout("<p style='height:90px'>In</p><p>End</p>", 400, {}, css);
            assert(line.warnings.empty() && std::abs(at(line, "End").y - (at(plain, "Body").y + 90)) < .01f);
            const auto small = test.layout("<div style='height:10px'><p>One</p><p>Two</p></div><p>End</p>", 400, {}, css);
            assert(small.warnings.size() == 1 && at(small, "End").y > at(small, "Two").y);
            const auto framed = test.layout("<div style='height:150px;border:1px solid #000'><p>In</p></div><p>End</p>", 400, {}, css);
            assert(framed.warnings.empty() && std::abs(at(framed, "End").y - (at(plain, "Body").y + 152)) < .01f);
            // Reserved space never opens another page by itself.
            const auto last = test.layout("<div style='height:900px'><p>In</p></div>", 400, {}, css);
            assert(last.height == 400);

            // Percentages of the parent's padding-box height.
            const auto pct = test.layout("<div style='" + frame + "'><div style='position:absolute;top:50%;left:0'>Mid"
                                         "</div><p>One</p><p>Two</p><p>Three</p><p>Four</p></div>", 400, {}, css);
            const auto one = at(pct, "One"), four = at(pct, "Four"), mid = at(pct, "Mid");
            const float pad_top = one.y - 6, pad_bottom = four.y + four.height + 6;
            assert(pct.warnings.empty() && std::abs(mid.y - (pad_top + (pad_bottom - pad_top) / 2)) < 4);

            // Absolute generated content: against the page and against its
            // positioned originating element.
            const auto gen = test.layout("<style>.w:before{content:'Mark';position:absolute;top:50px;left:20%}"
                                         ".t{position:relative}.t:after{content:'Tag';position:absolute;right:0;top:0}</style>"
                                         "<p class='w'>Body</p><p class='t'>Text</p>", 400, {}, css);
            assert(gen.warnings.empty());
            assert(at(gen, "Mark").x == 60 && at(gen, "Mark").y > 50 && at(gen, "Mark").y < 60);
            assert(at(gen, "Body").y == at(plain, "Body").y);
            assert(at(gen, "Tag").y == at(gen, "Text").y && std::abs(at(gen, "Tag").x + at(gen, "Tag").width - 300) < 1);
        }
        // M3 B (M0 case 11): a local multi-column element balances its
        // blocks into columns at the boundary nearest H * k / n;
        // the first and last margins collapse out, links and anchors move.
        {
            const auto at = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            const auto scene = test.layout("<p>Lead</p><section id='s' style='column-count:2;column-gap:20px'>"
                                           "<p>Alpha</p><p id='b'>Beta</p><p><a href='#x'>Gamma</a></p></section><p>After</p>",
                                           400);
            assert(scene.warnings.empty());
            const auto alpha = at(scene, "Alpha"), beta = at(scene, "Beta"), gamma = at(scene, "Gamma");
            // 300px wide: columns of 140 with a 20px gap.
            assert(beta.x == alpha.x + 160 && beta.y == alpha.y && gamma.x == beta.x && gamma.y > beta.y);
            const auto plain = test.layout("<p>Lead</p><p>Alpha</p>", 400);
            assert(alpha.y == at(plain, "Alpha").y);
            assert(scene.links.size() == 1 && scene.links.front().bounds.x == gamma.x);
            const auto anchor = std::ranges::find_if(scene.anchors, [](const auto& a) { return a.id == "b"; });
            assert(anchor != scene.anchors.end() && anchor->bounds.x == beta.x);
            // Below the taller column, plus the collapsed margins.
            const auto lines = gamma.y - beta.y;
            assert(at(scene, "After").y - gamma.y == lines);
        }
        // A decorated container keeps its background, border and padding,
        // its margins stay inside, and a rule separates occupied columns.
        {
            const auto at = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            const auto scene = test.layout("<div style='column-count:2;column-gap:20px;column-rule:2px solid #f00;"
                                           "background:#eee;border:3px solid #000;padding:5px'><p>Alpha</p><p>Beta</p></div>");
            assert(scene.warnings.empty());
            const auto alpha = at(scene, "Alpha"), beta = at(scene, "Beta");
            const auto plain = test.layout("<div style='border:3px solid #000;padding:5px'><p>Alpha</p></div>");
            assert(alpha.y == at(plain, "Alpha").y && alpha.x == at(plain, "Alpha").x);
            // Content 300 - 16 = 284: columns of 132, the rule centred in the gap.
            assert(beta.x == alpha.x + 152);
            const auto rule = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffff0000;
            });
            assert(rule != scene.commands.end() && rule->box.width == 2 && rule->box.x == alpha.x + 132 + 9);
            assert(std::ranges::any_of(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffeeeeee;
            }));
        }
        // Taller than a page, the columns fill page by page in reading order
        // and the rest is balanced; reported, never an error.
        {
            std::string body = "<section style='column-count:2'>";
            for (int i = 0; i < 40; ++i) body += "<p>Para" + std::to_string(i) + "</p>";
            body += "</section><p>After</p>";
            const auto scene = test.layout(body, 200);
            assert(std::ranges::any_of(scene.warnings, [](const auto& w) { return w.find("multi-column") != std::string::npos; }));
            std::vector<Box> paras;
            for (int i = 0; i < 40; ++i) {
                const auto word = "Para" + std::to_string(i);
                const auto c = std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == word; });
                assert(c != scene.commands.end());
                paras.push_back(c->box);
            }
            // Within a page, the first column before the second.
            for (int i = 1; i < 40; ++i) {
                const int page = int(paras[i].y / 200), before = int(paras[i - 1].y / 200);
                assert(page >= before);
                if (page == before) assert(paras[i].x > paras[i - 1].x || paras[i].y > paras[i - 1].y);
            }
            assert(int(paras.back().y / 200) > int(paras.front().y / 200));
        }
        // M3 B: content:url(...) generated content is an inline image, with
        // the pseudo box's inline margins.
        {
            const auto scene = test.layout("<p class='g'>Text</p>", 400, {}, "p.g::after{margin-left:5px;content:url(dot.png)}");
            assert(scene.warnings.empty());
            const auto text = std::ranges::find_if(scene.commands, [](const auto& c) { return c.text == "Text"; });
            const auto dot = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Image && c.text == "dot.png";
            });
            assert(text != scene.commands.end() && dot != scene.commands.end() && dot > text);
            assert(dot->box.width == 8 && dot->box.x == text->box.x + text->box.width + 5);
        }
        // M3 B (M0 case 09): a nested text float of definite width sits at
        // its edge of the outer float; following content is not wrapped
        // beside it, and that is reported.
        {
            const auto at = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            const auto exact = test.layout("<div style='float:left;width:140px'><div style='float:right;width:60px'>"
                                           "Alpha</div></div><p>Beta</p>");
            assert(exact.warnings.empty() && at(exact, "Alpha").x == 80 && at(exact, "Beta").x >= 140);
            const auto stacked = test.layout("<div style='float:left;width:140px'><div style='float:left;width:60px'>"
                                             "Alpha</div><p>Gamma</p></div><p>Beta</p>");
            assert(std::ranges::any_of(stacked.warnings, [](const auto& w) { return w.find("nested float") != std::string::npos; }));
            assert(at(stacked, "Gamma").y > at(stacked, "Alpha").y);
        }
        // M3 B (M0 case 10): a table inside a float is laid out like a
        // nested table; an automatic-width float shrinks to it.
        {
            const auto scene = test.layout("<div style='float:right'><table><tr><td>Key</td><td>Value</td></tr>"
                                           "</table></div><p>Body text beside the floated table.</p>");
            assert(scene.warnings.empty());
            const auto at = [&](std::string_view w) {
                return std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            assert(at("Value").x > at("Key").x && at("Value").y == at("Key").y);
            assert(at("Key").x > 150 && at("Value").x + at("Value").width <= 300);
            assert(at("Body").x == 0);
            assert(at("beside").x + at("beside").width < at("Key").x);
        }
        // A basic flex row lays its items side by side, at their content
        // width, stretched to the tallest (M0 case 16).
        {
            const auto scene = test.layout("<div style='display:flex'><div>Alpha</div><div>Beta</div></div>"
                                           "<div style='display:flex;align-items:center'>"
                                           "<div style='background:#eee;padding:4px'>Tall<br/>item</div>"
                                           "<div style='width:60px'>Mid</div><div>Last</div></div><p>After</p>");
            assert(scene.warnings.empty());
            const auto at = [&](std::string_view w) {
                return std::ranges::find_if(scene.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            assert(at("Beta").y == at("Alpha").y && at("Beta").x >= at("Alpha").x + at("Alpha").width - 0.5f &&
                   at("Beta").x < at("Alpha").x + at("Alpha").width + 2);
            assert(at("Mid").x > at("Tall").x && at("Last").x >= at("Mid").x + 60 - 0.5f);
            assert(at("Mid").y > at("Tall").y && at("Mid").y < at("item").y);
            assert(at("After").y > at("item").y);
        }
        // Vertical inline backgrounds are not painted yet, and say so.
        assert(warns("<p style='writing-mode:vertical-rl'><span style='background-image:"
                     "linear-gradient(to right,red,blue)'>Alpha</span></p>", "gradient"));
        assert(warns("<p style='writing-mode:vertical-rl'><span style='background-image:url(tile.png)'>"
                     "Alpha</span></p>", "background-image"));
        {
            // A missing resource is a resource diagnostic, not an approximation.
            const auto scene = test.layout(
                "<p><span style='border-bottom:4px solid;border-image:url(wave.svg) 0 0 4 repeat'>Wavy</span></p>");
            assert(scene.warnings.size() == 1 && scene.warnings[0].find("Missing border image") != std::string::npos);
            assert(bookcore::html::classify_warning(scene.warnings[0]).code == bookcore::html::DiagnosticCode::ResourceUnavailable);
        }
        // Inline background layers: colour then image per line fragment,
        // beneath the text, clipped to the fragment; edges stay solid.
        {
            const auto scene = test.layout("<p>Plain <span style='background:#00f url(dot.png) repeat-x;"
                                           "border-bottom:2px solid #f00'>Tiled words</span> end</p>");
            assert(scene.warnings.empty());
            const auto blue = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xff0000ff;
            });
            const auto dot = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Image && c.text == "dot.png";
            });
            const auto tiled = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("Tiled");
            });
            assert(blue < dot && dot < tiled && std::abs(dot->box.x - blue->box.x) < 1 && std::abs(dot->box.y - blue->box.y) < 1);
            assert(std::ranges::count_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xff0000ff;
            }) == 1);
            assert(std::ranges::any_of(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffff0000 && c.box.height == 2;
            }));
            assert(!warns("<p><span style='background:url(dot.png)'>A</span></p>", "background-image"));
        }
        // An available inline border-image (a wavy underline) is painted per
        // line fragment, beneath the text, replacing the solid edge.
        {
            const auto scene = test.layout("<p>Plain <span style='border-bottom:4px solid #f00;"
                                           "border-image:url(tile.png) 0 0 4 repeat'>Wavy words</span> end</p>");
            assert(scene.warnings.empty());
            const auto slices = std::ranges::count_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::ImageSlice;
            });
            const auto slice = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::ImageSlice;
            });
            const auto wavy = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && c.text.starts_with("Wavy");
            });
            assert(slices >= 1 && slice < wavy && slice->box.y >= wavy->box.y + wavy->box.height);
            assert(std::ranges::none_of(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xffff0000;
            }));
        }
        // Rounded borders, inset shadows and opacity are painted.
        for (const auto* exact : {"<div style='background:#eee;border:1px solid;border-radius:8px'>Alpha</div>",
                                  "<div style='box-shadow:inset 2px 2px 4px #000'>Alpha</div>",
                                  "<p style='opacity:.5'>Alpha</p>", "<p style='outline:2px solid'>Alpha</p>"})
            assert(test.layout(exact).warnings.empty());
        // text-shadow is painted as nodeless shadow copies before
        // the text, back to front, offset and with the blur radius.
        {
            const auto scene = test.layout("<p style='color:#000;text-shadow:2px 3px 4px #f00, 1px 1px currentColor'>"
                                           "Alpha</p>");
            assert(scene.warnings.empty());
            std::vector<const Command*> shadows;
            const Command* text = nullptr;
            for (const auto& c : scene.commands) {
                if (c.kind == CommandKind::TextShadow) shadows.push_back(&c);
                if (c.kind == CommandKind::Text && !text) text = &c;
            }
            assert(shadows.size() == 2 && text && shadows[1] < text);
            assert(shadows[0]->color == 0xff000000 && shadows[0]->text_x == text->text_x + 1);  // back layer first
            assert(shadows[1]->color == 0xffff0000 && shadows[1]->blur_radius == 4 &&
                   shadows[1]->text_baseline == text->text_baseline + 3 && !shadows[1]->text_node);
        }
        // A radius on a box that paints nothing changes nothing.
        assert(test.layout("<div style='border-radius:8px'>Alpha</div>").warnings.empty());
        // No false positives: one flex item, plain inline-block, an image.
        assert(test.layout("<div style='display:flex'><div>Only</div></div>").warnings.empty());
        assert(test.layout("<p><span style='display:inline-block'>A</span> <img src='a' width='4' height='4'/></p>")
                   .warnings.empty());
    }
    // Block background images and gradients are painted (M3 A): one clip
    // per layer, tiles positioned in the box, nothing reported.
    {
        const auto count = [](const Scene& s, CommandKind kind) {
            return std::ranges::count_if(s.commands, [&](const auto& c) { return c.kind == kind; });
        };
        const auto first = [](const Scene& s, CommandKind kind) {
            return std::ranges::find_if(s.commands, [&](const auto& c) { return c.kind == kind; });
        };
        auto scene = test.layout("<div style='background:linear-gradient(to right,red,blue);padding:12px'>Alpha</div>");
        assert(scene.warnings.empty() && count(scene, CommandKind::LinearGradient) == 1);
        const auto gradient = first(scene, CommandKind::LinearGradient);
        assert(gradient->gradient && std::prev(gradient)->kind == CommandKind::Clip);
        assert(gradient->box.width == 300 && gradient->box.height == 44);

        scene = test.layout("<div style='background:url(tile.png) no-repeat right top;padding:12px'>Alpha</div>");
        assert(scene.warnings.empty() && count(scene, CommandKind::Image) == 1);
        const auto tile = first(scene, CommandKind::Image);
        assert(tile->text == "tile.png" && tile->box.x == 260 && tile->box.y == 0 && tile->box.width == 40);
        // The background is painted beneath the text.
        assert(tile < first(scene, CommandKind::Text));

        scene = test.layout("<div style='background-image:url(tile.png);background-repeat:repeat-x'>Alpha</div>");
        assert(count(scene, CommandKind::Image) == 8);
        scene = test.layout("<div style='background-image:url(tile.png);background-size:cover'>Alpha</div>");
        assert(count(scene, CommandKind::Image) == 1 && first(scene, CommandKind::Image)->box.width == 300);

        // One positioning area for a box with several child paragraphs: a
        // non-repeating image is painted once, at the box's top.
        scene = test.layout("<div style='background:url(tile.png) no-repeat'><p>One</p><p>Two</p><p>Three</p></div>");
        std::size_t painted = 0;
        for (const auto& c : scene.commands)
            if (c.kind == CommandKind::Image) painted += c.box.y == 0 ? 1 : 100;
        // Later fragments clip the tile away, so it is painted exactly once.
        assert(scene.warnings.empty() && painted == 1);
        // A box continued on a later page restarts its background: reported.
        std::string body;
        for (int i = 0; i < 12; ++i) body += "<p>Line " + std::to_string(i) + "</p>";
        scene = test.layout("<div style='background:url(tile.png) no-repeat'>" + body + "</div>", 120);
        assert(std::ranges::any_of(scene.warnings, [](const auto& w) {
            return w.find("restarts on each box fragment") != std::string::npos;
        }));
        // A block border-image replaces the border style: nine-slice pieces,
        // no solid rules. Edges a page break cuts through are sliced away.
        scene = test.layout("<div style='border:6px solid #00ff00;border-image:url(tile.png) 5 round'>Alpha</div>");
        assert(scene.warnings.empty() && count(scene, CommandKind::ImageSlice) >= 8);
        assert(std::ranges::none_of(scene.commands, [](const auto& c) {
            return c.kind == CommandKind::Fill && c.color == 0xff00ff00;
        }));
        scene = test.layout("<div style='border:6px solid;border-image:url(tile.png) 5 stretch'>" + body + "</div>",
                            120);
        std::size_t top_edges = 0;
        for (const auto& c : scene.commands)
            if (c.kind == CommandKind::ImageSlice && c.image_source.y == 0 && c.image_source.height < 1) {
                // A top-row piece: only on the first page (slot 0).
                assert(c.box.y < 120);
                ++top_edges;
            }
        assert(top_edges == 3 && scene.height > 120);
        // list-style-image: the natural-size marker sits in the gutter with
        // its bottom on the first baseline; inside markers precede the text.
        scene = test.layout("<ul style='list-style-image:url(tile.png);margin:0;padding-left:60px'><li>Item</li></ul>");
        assert(scene.warnings.empty() && count(scene, CommandKind::Image) == 1);
        const auto marker = first(scene, CommandKind::Image);
        const auto item = first(scene, CommandKind::Text);
        assert(marker->box.width == 40 && marker->box.height == 20 && marker->box.x + 40 < item->box.x);
        assert(marker->box.y == 0);  // taller than the ascent: clamped to the line top
        scene = test.layout("<ul style='list-style-image:url(dot.png);margin:0;padding-left:60px'><li>Item</li></ul>");
        const auto dot = first(scene, CommandKind::Image);
        assert(std::abs(dot->box.y + 8 - first(scene, CommandKind::Text)->text_baseline) < 0.5f);
        // Content past a set height is reported, never silently shown.
        const auto notes = [&](const char* body) { return test.layout(body).warnings; };
        assert(notes("<p style='margin:0;height:100px'>Aa</p>").empty());
        assert(notes("<div style='height:9px'><p>Aa</p><p>Bb</p></div><p>Cc</p>").size() == 1);
        assert(notes("<p style='margin:0;height:0;overflow:hidden'>Aa</p><p>Cc</p>").size() == 1);
        // An atomic box paints its shadow, rounded corners, clip and opacity
        // as one group, with no link hits outside the clip.
        for (const auto* place : {"display:inline-block", "position:absolute;top:0;left:0"}) {
            const auto s = test.layout("<p>A <span style='" + std::string(place) + ";width:40px;height:10px;line-height:8px;overflow:hidden;"
                "opacity:.5;border:2px solid #000;border-radius:6px;background:#eee;box-shadow:1px 1px 2px #000'>"
                "<a href='#x'>Bb</a><br/><a href='#y'>Cc</a><br/><a href='#z'>Dd</a><br/>Ee</span></p>");
            assert(s.warnings.empty() && s.links.size() < 3 && count(s, CommandKind::BoxShadow) == 1);
            assert(count(s, CommandKind::OpacityBegin) == 1 && count(s, CommandKind::OpacityEnd) == 1);
            assert(count(s, CommandKind::FillPath) == 1 && count(s, CommandKind::ClipPath) == 3);
            assert(count(s, CommandKind::Restore) == 3);
            for (const auto& link : s.links) assert(link.bounds.height <= 10.01f);
            (void)deserialize_scene(serialize_scene(s));
        }
        // An inline box is painted once per line, around whatever it holds:
        // one rounded fill and one border per fragment, inner boxes on top.
        const std::string pill = "border:1px solid #888;border-radius:3px;padding:1px 4px;background:#ddd";
        auto framed = test.layout("<p>A <span style='" + pill + "'>one <b style='border:1px solid #00f'>two</b> "
                                  "<i>three</i></span> b</p>");
        assert(framed.warnings.empty());
        assert(count(framed, CommandKind::Fill) == 1 + 4 && count(framed, CommandKind::FillPath) == 1);
        std::string longer;
        for (int i = 0; i < 30; ++i) longer += "word ";
        framed = test.layout("<p>A <span style='" + pill + "'>" + longer + "</span> b</p>");
        const auto fragments = count(framed, CommandKind::Fill);
        assert(framed.warnings.empty() && fragments > 2);
        // Each is cut out of the whole box: its fill and its border.
        assert(count(framed, CommandKind::ClipPath) == fragments && count(framed, CommandKind::Clip) == 2 * fragments);
        // A gradient, round corners and shadows go on from line to line.
        for (const bool rtl : {false, true}) {
            const std::string direction = rtl ? "direction:rtl" : "direction:ltr";
            const auto sliced = test.layout("<p style='text-align:justify;" + direction + "'><span style='" + direction +
                                            ";background:linear-gradient(to right,red,blue) no-repeat border-box;border-radius:25%/50%;border:2px solid #0f0;"
                                            "box-shadow:3px 3px #00f,inset 2px 2px #ff0'>" + longer + "</span></p>");
            assert(sliced.warnings.empty());
            std::vector<Box> whole, part;
            for (std::size_t i = 0; i < sliced.commands.size(); ++i) {
                const auto& c = sliced.commands[i];
                if (c.kind != CommandKind::LinearGradient) continue;
                whole.push_back(c.box);
                for (auto k = i; k-- > 0;)
                    if (sliced.commands[k].kind == CommandKind::Clip) {
                        part.push_back(sliced.commands[k].box);
                        break;
                    }
            }
            assert(whole.size() > 2 && whole.size() == part.size());
            assert(count(sliced, CommandKind::BoxShadow) == 2 * whole.size());
            float total = 0, before = 0;
            for (const auto& p : part) total += p.width;
            for (std::size_t i = 0; i < whole.size(); ++i) {
                const float left = rtl ? total - before - part[i].width : before;
                assert(std::abs(whole[i].width - whole[0].width) < .1f && std::abs(whole[i].width - total) < 6);
                assert(std::abs(part[i].x - whole[i].x - left) < 6);
                before += part[i].width;
            }
        }
        framed = test.layout("<p><u style='padding:0 20px'>Aa</u></p>");
        const auto line = first(framed, CommandKind::TextDecoration);
        const auto word = first(framed, CommandKind::Text);
        assert(line->box.x == word->box.x && std::abs(line->box.width - word->box.width) < 0.01f);
        // Elements CSS renders like a span do not reject the chapter.
        assert(test.layout("<p><font>a</font> <big>b</big> <strike>c</strike> <x-y>d</x-y></p>").warnings.empty());
        // One line shares one baseline whatever its text sizes, and a zero
        // line height adds nothing to the line (CSS 2, 10.8.1).
        const auto lines = [&](const char* body) {
            const auto s = test.layout(body);
            std::vector<float> out;
            for (const auto& c : s.commands) if (c.kind == CommandKind::Text && c.text != " ") out.push_back(c.text_baseline);
            return out;
        };
        const auto sizes = lines("<p style='margin:0;line-height:32px'>Aa <span style='font-size:30px'>Bb</span> "
                                 "<small>Cc</small></p>");
        assert(sizes.size() >= 3);
        for (const auto y : sizes) assert(std::abs(y - sizes.front()) < 0.01f);
        const auto plain = lines("<p style='margin:0'>Aa</p><p style='margin:0'>Bb</p>");
        const auto raised = lines("<p style='margin:0'>Aa<sup style='line-height:0'>2</sup></p><p style='margin:0'>Bb</p>");
        assert(std::abs(plain.front() - raised.front()) < 0.01f && raised[1] < raised[0]);
        assert(std::abs(plain.back() - raised.back()) < 0.01f);
        scene = test.layout("<ul style='list-style:url(tile.png) inside;margin:0;padding:0'><li>Item</li></ul>");
        assert(count(scene, CommandKind::Image) == 1 &&
               first(scene, CommandKind::Image)->box.x < first(scene, CommandKind::Text)->box.x);
        // A missing resource is reported and skipped.
        scene = test.layout("<div style='background-image:url(gone.png)'>Alpha</div>");
        assert(count(scene, CommandKind::Image) == 0);
        assert(std::ranges::any_of(scene.warnings, [](const auto& w) {
            return w.find("Missing background image") != std::string::npos;
        }));
    }
    // Inline box borders (M3 A): the block-axis edges are painted under and
    // over the glyphs of the box; the other edges are reported.
    {
        const auto fills = [](const Scene& s, std::uint32_t color) {
            std::vector<Box> out;
            for (const auto& c : s.commands)
                if (c.kind == CommandKind::Fill && c.color == color) out.push_back(c.box);
            return out;
        };
        auto scene = test.layout("<p>Plain <span style='border-bottom:2px solid #ff0000;padding-bottom:1px'>Wavy"
                                 "</span> after</p>");
        assert(scene.warnings.empty());
        const auto under = fills(scene, 0xffff0000);
        assert(!under.empty());
        float left = 1e9, right = -1e9, text_bottom = 0;
        for (const auto& b : under) left = std::min(left, b.x), right = std::max(right, b.x + b.width);
        for (const auto& c : scene.commands)
            if (c.kind == CommandKind::Text && c.text.starts_with("W")) text_bottom = c.box.y + c.box.height;
        assert(under.front().height == 2 && under.front().y == text_bottom + 1);
        assert(left > 0 && right < 300);  // only beneath the span
        // Start and end borders and padding take inline space on the cells
        // that open and close the box, and are painted there; a box split
        // across lines has each edge once. RTL text still reports them.
        {
            const auto text = [](const Scene& s, std::string_view w) {
                return std::ranges::find_if(s.commands, [&](const auto& c) { return c.text == w; })->box;
            };
            const auto plain = test.layout("<p>Ab <span>Side text</span> after</p>");
            scene = test.layout("<p>Ab <span style='border-left:2px solid #ff0000;border-right:3px solid #0000ff;"
                                "padding:0 4px'>Side text</span> after</p>");
            assert(scene.warnings.empty());
            const auto red = fills(scene, 0xffff0000), blue = fills(scene, 0xff0000ff);
            assert(red.size() == 1 && blue.size() == 1 && red[0].width == 2 && blue[0].width == 3);
            const auto side = text(scene, "Side"), word = text(scene, "text"), after = text(scene, "after");
            assert(std::abs(side.x - red[0].x - 6) < 1 && side.x - text(plain, "Side").x == 6);
            assert(std::abs(blue[0].x - word.x - word.width - 4) < 1);
            assert(after.x - text(plain, "after").x == 6 + 7);
            assert(std::abs(red[0].y - side.y) < 1 && std::abs(red[0].height - side.height) < 1);  // the content area, no vertical padding
            std::string many;
            for (int i = 0; i < 30; ++i) many += "word ";
            const auto wrapped = test.layout("<p><span style='border-left:2px solid #ff0000;border-right:2px solid #0000ff'>" +
                                             many + "end</span></p>");
            assert(fills(wrapped, 0xffff0000).size() == 1 && fills(wrapped, 0xff0000ff).size() == 1);
            assert(fills(wrapped, 0xffff0000)[0].y < fills(wrapped, 0xff0000ff)[0].y);
            // In right-to-left text the same edges, at the ends of what is seen.
            scene = test.layout("<p dir='rtl'>Ab <span style='border-left:2px solid #ff0000;border-right:3px solid #0000ff'>"
                                "Side</span></p>");
            assert(scene.warnings.empty());
            assert(fills(scene, 0xffff0000).size() == 1 && fills(scene, 0xff0000ff).size() == 1);
            assert(std::abs(text(scene, "Side").x - fills(scene, 0xffff0000)[0].x - 2) < 1);
            assert(std::abs(fills(scene, 0xff0000ff)[0].x - text(scene, "Side").x - text(scene, "Side").width) < 1);
            // A hidden picture keeps its room, and the chapter its layout.
            scene = test.layout("<p>x<img src='image.png' style='visibility:hidden;width:50px;height:20px'/>y</p>");
            assert(scene.warnings.empty() && text(scene, "y").x - text(scene, "x").x > 50);
            assert(std::ranges::none_of(scene.commands, [](const auto& c) { return c.kind == CommandKind::Image; }));
            // What a narrow box cannot hold sticks out of it.
            scene = test.layout("<p>x<span style='display:inline-block;width:2px;height:9px'>W</span>y</p>");
            assert(scene.warnings.empty() || scene.warnings[0].find("plain") == std::string::npos);
        }
        // Dotted, dashed and double block borders keep their width and are
        // painted per style; 3-D styles are painted solid, reported.
        const auto solid = test.layout("<div style='border-top:6px solid #00ff00'>Alpha</div>");
        scene = test.layout("<div style='border-top:6px dotted #00ff00'>Alpha</div>");
        assert(scene.warnings.empty() && fills(scene, 0xff00ff00).empty() && fills(solid, 0xff00ff00).size() == 1);
        const auto stroke = std::ranges::find_if(scene.commands, [](const auto& c) {
            return c.kind == CommandKind::StrokePath;
        });
        assert(stroke != scene.commands.end() && stroke->round_caps && stroke->stroke_width == 6 &&
               stroke->dashes.size() == 2 && stroke->dashes[0] == 0 && std::abs(stroke->dashes[1] - 12) < 1 && std::prev(stroke)->kind == CommandKind::Clip);
        const auto dashed = test.layout("<div style='border-top:6px dashed #00ff00'>Alpha</div>");
        assert(std::ranges::any_of(dashed.commands, [](const auto& c) {
            return c.kind == CommandKind::StrokePath && !c.round_caps && c.dashes.size() == 2 && c.dashes[0] == 12 && std::abs(c.dashes[1] - 6) < 1;
        }));
        const auto twice = test.layout("<div style='border-top:6px double #00ff00'>Alpha</div>");
        const auto thirds = fills(twice, 0xff00ff00);
        assert(thirds.size() == 2 && thirds[0].height == 2 && thirds[1].y == thirds[0].y + 4);
        // 3-D styles are shaded per side (paint::shade): a top
        // groove is a dark outer band over a light inner one; inset is dark
        // on top and light at the bottom.
        const auto groove = test.layout("<div style='border-top:6px groove #00ff00'>Alpha</div>");
        const auto dark = fills(groove, 0xff00aa00), light = fills(groove, 0xff55ff55);
        assert(groove.warnings.empty() && dark.size() == 1 && light.size() == 1);
        assert(dark[0].height == 3 && light[0].y == dark[0].y + 3);
        const auto ridge = test.layout("<div style='border-bottom:6px ridge #00ff00'>Alpha</div>");
        const auto r_dark = fills(ridge, 0xff00aa00), r_light = fills(ridge, 0xff55ff55);
        assert(r_dark.size() == 1 && r_light.size() == 1 && r_dark[0].y > r_light[0].y);
        const auto inset = test.layout("<div style='border-top:2px inset #00ff00;border-bottom:2px inset #00ff00'>A</div>");
        const auto i_dark = fills(inset, 0xff00aa00), i_light = fills(inset, 0xff55ff55);
        assert(inset.warnings.empty() && i_dark.size() == 1 && i_light.size() == 1 && i_light[0].y > i_dark[0].y);
        const auto y_of = [](const Scene& s) {
            for (const auto& c : s.commands) if (c.kind == CommandKind::Text) return c.box.y;
            return -1.f;
        };
        assert(y_of(scene) == y_of(solid) && y_of(scene) >= 6);
    }
    // Checkpoints restore through every new paint kind: background tiles,
    // gradients, nine-slice pieces, styled rules, text shadows, image markers.
    {
        std::string body = "<div style='background:url(tile.png);border:6px solid;"
                           "border-image:url(tile.png) 5 round'>";
        for (int i = 0; i < 8; ++i)
            body += "<p style='border-bottom:3px dotted #00f;text-shadow:1px 1px #888'>Shadow " +
                    std::to_string(i) + "</p>";
        body += "</div><div style='background:linear-gradient(red,blue)'>";
        for (int i = 0; i < 6; ++i) body += "<p style='border-top:6px double'>Rule " + std::to_string(i) + "</p>";
        body += "</div><ul style='list-style-image:url(dot.png)'>";
        for (int i = 0; i < 6; ++i) body += "<li>Item " + std::to_string(i) + "</li>";
        body += "</ul><p>";
        // One paragraph across pages with atomic inline-blocks and a link.
        for (int i = 0; i < 24; ++i)
            body += "Lead <span id='ib" + std::to_string(i) + "' style='display:inline-block;border:2px solid;"
                    "background:#ddd'>box <a href='#ib0'>" + std::to_string(i) + "</a> end</span> tail "
                    "<audio controls='' style='width:60px'></audio> ";
        body += "</p><table><tr><td><div style='background:#eee;border:1px dashed #00f'>";
        for (int i = 0; i < 12; ++i) body += "<p>Cell line " + std::to_string(i) + "</p>";
        body += "</div></td></tr></table>";
        for (int i = 0; i < 4; ++i)
            body += "<p style='float:right;width:90px'>Float <img src='dot.png' width='8' height='8' "
                    "style='box-shadow:1px 1px 2px #888'/> " +
                    std::to_string(i) + "</p><p>Beside a floated icon paragraph " + std::to_string(i) + ".</p>"
                    "<figure><img src='tile.png' width='40' height='20' style='box-shadow:2px 2px 3px #444'/>"
                    "<figcaption>Cap <img src='dot.png' width='8' height='8'/></figcaption></figure>";
        // A rounded, shadowed box across pages.
        body += "<div style='background:#eef;border-radius:10px;box-shadow:2px 2px 6px #888'>";
        for (int i = 0; i < 8; ++i) body += "<p>Round " + std::to_string(i) + "</p>";
        body += "</div>";
        // A line taller than an empty page overflows it.
        body += "<p style='padding:30px 0'>Big <img src='tile.png' style='width:20px;height:120px'/> pic</p><p>Next</p>";
        // M3 B: generated images, shifted blocks, inline start and end
        // edges, flex rows and tables inside floats across pages.
        for (int i = 0; i < 4; ++i)
            body += "<p class='g'>Generated " + std::to_string(i) + "</p>"
                    "<div style='position:relative;left:6px;top:2px'><p>Shifted <span style='border-left:2px solid red;"
                    "padding:0 3px'>edge " + std::to_string(i) + "</span> text</p></div>"
                    "<div style='display:flex'><div>Flex</div><div>Row " + std::to_string(i) + "</div></div>"
                    "<div style='float:right'><table><tr><td>Cell " + std::to_string(i) + "</td></tr></table></div>"
                    "<p>Beside the table float.</p>";
        // Local columns, short and taller than a page.
        body += "<section style='column-count:2'><p>Col A</p><p><a href='#x'>Col B</a></p></section>";
        body += "<section style='column-count:2'>";
        for (int i = 0; i < 16; ++i) body += "<p>Long " + std::to_string(i) + "</p>";
        body += "</section><p>Tail</p>";
        // Positioned boxes: in positioned containers across pages, static,
        // and against the page.
        for (int i = 0; i < 6; ++i)
            body += "<div style='position:relative'><p>Holder " + std::to_string(i) + "</p>"
                    "<div style='position:absolute;right:0;top:0;background:#fcc;border:1px solid #000;"
                    "border-radius:4px;opacity:.6;overflow:hidden;box-shadow:1px 1px 2px #000'><a href='#x'>Tag " +
                    std::to_string(i) + "</a></div><div style='position:absolute;width:40px'>Static " +
                    std::to_string(i) + "</div><p>Under " + std::to_string(i) + "</p></div>";
        // A containing block over several pages, with boxes before, in and
        // after the text that a resumed cursor starts from.
        body += "<div style='position:relative;padding:4px'><div style='padding:3px'>";
        for (int i = 0; i < 40; ++i) {
            body += "<p>Code <span style='border:1px solid #888;border-radius:3px;padding:1px 2px;background:#ddd'>"
                    "inline code that wraps over a few lines of this page</span></p>";
            body += "<p>Long " + std::to_string(i) + "<span style='position:absolute;left:150px;top:0'>Pin " +
                    std::to_string(i) + "</span></p>";
            if (i % 9 == 4) body += "<div style='position:absolute;right:0;bottom:0'>Low</div>";
        }
        body += "<div style='position:absolute;right:0;bottom:0'>Last</div></div></div>";
        body += "<p style='position:absolute;top:5px;left:5px'>Corner</p>";
        const std::string canvas = "body{background:#fff url(dot.png) repeat-x}p.g::after{content:url(tile.png)}";
        Host host;
        PageCursor full(Fixture::source(body, canvas), "inline.xhtml", 300, 120, host, test.fonts, {});
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (full.next()) if (!full.done()) checkpoints.push_back(full.checkpoint("paint"));
        const auto expected = full.finish();
        assert(checkpoints.size() >= 3);
        assert(std::ranges::any_of(expected.warnings, [](const auto& w) { return w.find("overflows") != std::string::npos; }));
        // The canvas image repeats along the top of the first page only.
        const auto top_dots = std::ranges::count_if(expected.commands, [](const auto& c) {
            return c.kind == CommandKind::Image && c.text == "dot.png" && c.box.y == 0;
        });
        assert(top_dots == 38 && std::ranges::none_of(expected.commands, [](const auto& c) {
            return c.kind == CommandKind::Image && c.text == "dot.png" && c.box.y >= 120 && c.box.height == 8 &&
                   c.box.width == 8 && std::fmod(c.box.y, 120.f) == 0;
        }));
        for (const auto kind : {CommandKind::Image, CommandKind::ImageSlice, CommandKind::LinearGradient,
                                CommandKind::StrokePath, CommandKind::TextShadow, CommandKind::Clip,
                                CommandKind::Ellipse, CommandKind::BoxShadow, CommandKind::ClipPath})
            assert(std::ranges::any_of(expected.commands, [&](const auto& c) { return c.kind == kind; }));
        for (const auto& checkpoint : checkpoints) {
            Host again_host;
            PageCursor resumed(Fixture::source(body, canvas), "inline.xhtml", 300, 120, again_host, test.fonts, {});
            resumed.restore(checkpoint, "paint");
            const auto again = resumed.finish();
            assert(again.commands.size() == expected.commands.size());
            for (std::size_t i = 0; i < again.commands.size(); ++i)
                assert(again.commands[i].kind == expected.commands[i].kind &&
                       again.commands[i].text == expected.commands[i].text &&
                       again.commands[i].box.y == expected.commands[i].box.y);
        }
    }
    // A page can begin anywhere in these: spaces grow for justification,
    // words break in the room of a table, hidden and empty pictures leave
    // no paint, and a line in a style of its own ends before a break.
    {
        std::string body;
        for (int i = 0; i < 6; ++i) {
            std::string words;
            for (int k = 0; k < 60; ++k) words += k % 7 == 3 ? "justification " : "word ";
            body += "<p class='j'>Start <span class='g'>" + words + "</span> end <img src='dot.png' style='visibility:hidden'/>"
                    "<img src='dot.png' style='width:0;height:0'/></p><p>After<img src='dot.png' style='visibility:hidden'/></p>"
                    "<p class='f'>Opening <b>words</b> here <i>\u0639\u0631\u0628\u064adelta</i> of " + words + "<br/>" + words + "</p>"
                    "<table><tr><td>" + std::string(60, 'w') + "</td><td>" + words + "</td></tr></table>"
                    "<p><u style='text-shadow:1px 1px red'>" + words + "</u></p>";
        }
        const std::string css = ".j{text-align:justify}.g{background:linear-gradient(to right,red,blue);border-radius:9px;padding:0 3px;"
                                "box-shadow:2px 2px #888}.f::first-line{font-size:20px}.f::first-letter{font-size:30px}td{word-break:break-all}";
        Host host;
        PageCursor full(Fixture::source(body, css), "inline.xhtml", 300, 120, host, test.fonts, {});
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (full.next()) if (!full.done()) checkpoints.push_back(full.checkpoint("slice"));
        const auto expected = serialize_scene(full.finish());
        assert(checkpoints.size() > 20);
        for (const auto& checkpoint : checkpoints) {
            Host again_host;
            PageCursor resumed(Fixture::source(body, css), "inline.xhtml", 300, 120, again_host, test.fonts, {});
            resumed.restore(checkpoint, "slice");
            assert(serialize_scene(resumed.finish()) == expected);
        }
    }
    // text-transform paints transformed text over unchanged source offsets
    // (Standard Ebooks: var{font-variant:small-caps;text-transform:lowercase}).
    {
        const auto scene = test.layout("<p><var>RO</var>, <span class='u'>quiet words</span> "
                                       "<span class='c'>hello world</span></p>", 400, {},
                                       "var{text-transform:lowercase}.u{text-transform:uppercase}"
                                       ".c{text-transform:capitalize}");
        std::string painted;
        for (const auto& c : scene.commands) if (c.kind == CommandKind::Text) painted += c.text;
        assert(painted.find("ro,") != std::string::npos && painted.find("QUIET") != std::string::npos);
        assert(painted.find("Hello") != std::string::npos && painted.find("World") != std::string::npos);
        for (const auto& c : scene.commands)
            if (c.kind == CommandKind::Text && c.text == "ro") assert(c.source_end - c.source_begin == 2);
        // Automatic hyphens and list markers are shaped without a source node
        // (Standard Ebooks: body{hyphens:auto} with lowercase small caps).
        {
            std::string words;
            for (int i = 0; i < 12; ++i) words += "incomprehensibilities extraordinarily ";
            const auto hyphenated = test.layout("<p lang='en'><b>" + words + "</b></p><ol><li>Item</li></ol>", 2000,
                {}, "body{hyphens:auto}b{text-transform:lowercase}li{text-transform:uppercase}");
            const bool hyphen = std::ranges::any_of(hyphenated.commands, [](const Command& c) {
                return c.kind == CommandKind::Text && !c.text_node && (c.text == "\u2010" || c.text == "-");
            });
            assert(hyphen);
        }
        std::string body;
        for (int i = 0; i < 30; ++i) body += "<p class='u'>shouted paragraph " + std::to_string(i) + "</p>";
        Host host;
        PageCursor full(Fixture::source(body, ".u{text-transform:uppercase}"), "inline.xhtml", 300, 120, host,
                        test.fonts, {});
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (full.next()) if (!full.done()) checkpoints.push_back(full.checkpoint("tt"));
        const auto expected = full.finish();
        assert(checkpoints.size() >= 3);
        Host again_host;
        PageCursor resumed(Fixture::source(body, ".u{text-transform:uppercase}"), "inline.xhtml", 300, 120,
                           again_host, test.fonts, {});
        resumed.restore(checkpoints[1], "tt");
        assert(resumed.finish().commands.size() == expected.commands.size());
    }
    // Size 0 hides only the letters it is given to: a first letter shares its
    // node with the text after it, and a formula has nothing to be laid out with.
    for (const std::string css : {"p::first-letter{font-size:0}", "p{font-size:0}p::first-letter{font-size:20px}",
                                  "p::first-letter{visibility:hidden}", "p{visibility:hidden}p::first-letter{visibility:visible}"}) {
        std::string body;
        // The second paragraph is shown as plain content.
        for (int i = 0; i < 12; ++i) body += "<p>Alpha</p><table><tr><td>cell</td></tr></table>"
                                                "<div style='display:flex'><div><p style='position:absolute'>Alpha</p></div></div>";
        Host host;
        PageCursor full(Fixture::source(body, css), "inline.xhtml", 300, 120, host, test.fonts, {});
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (full.next()) if (!full.done()) checkpoints.push_back(full.checkpoint("zero"));
        const auto scene = full.finish();
        const auto letters = std::string(css.starts_with("p{") ? "A" : "lpha");
        assert(std::ranges::any_of(scene.commands, [&](const auto& c) { return c.text == letters; }));
        assert(std::ranges::none_of(scene.commands, [](const auto& c) { return c.text == "Alpha"; }));
        assert(checkpoints.size() > 2);
        for (const auto& checkpoint : checkpoints) {
            Host again_host;
            PageCursor resumed(Fixture::source(body, css), "inline.xhtml", 300, 120, again_host, test.fonts, {});
            resumed.restore(checkpoint, "zero");
            assert(serialize_scene(resumed.finish()) == serialize_scene(scene));
        }
    }
    for (const std::string body : {"<p style='font-size:0'>A<math><mfrac><mi>x</mi><mi>y</mi></mfrac></math></p><p>After</p>",
                                   "<div style='font-size:0'><math display='block'><mi>x</mi></math></div><p>After</p>",
                                   "<p><math><mi style='font-size:0'>x</mi><mi>y</mi></math></p><p>After</p>"}) {
        const auto scene = test.layout(body);
        assert(std::ranges::any_of(scene.commands, [](const auto& c) { return c.text == "After"; }));
        assert(scene.math.empty());
    }
    // M3 A (case 04): ::first-letter is an inline box over the same DOM
    // node. Offsets stay contiguous, the letter is larger, nothing is lost.
    {
        const auto scene = test.layout("<p>Alpha beta</p>", 400, {}, "p::first-letter{font-size:200%;color:red}");
        const Command* letter = nullptr;
        const Command* rest = nullptr;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text) continue;
            if (c.text == "A") letter = &c;
            if (c.text.rfind("lpha", 0) == 0) rest = &c;
        }
        assert(letter && rest && letter->text_node && letter->text_node == rest->text_node);
        assert(letter->source_begin == 0 && letter->source_end == 1 && rest->source_begin == 1);
        assert(letter->box.height > rest->box.height && letter->color != rest->color);
        const auto rejected = [&](const std::string& css) {
            return plain_content(test.layout("<p>Alpha</p>", 400, {}, css));
        };
        assert(!rejected("p::first-letter{float:left;font-size:300%}"));  // drop cap: a text float
        assert(!rejected("p::first-line{color:red}"));  // approximated with a diagnostic
    }
    // M2a follow-up (account corpus): a cell picture wider than its column
    // scales into the cell instead of failing the table.
    {
        const auto scene = test.layout("<table><tr><td><img src='wide.png' width='600' height='300'/></td>"
                                       "<td>Side text</td></tr></table>");
        const Command* image = nullptr;
        float side = -1;
        for (const auto& c : scene.commands) {
            if (c.kind == CommandKind::Image) image = &c;
            if (c.kind == CommandKind::Text && c.text == "Side") side = c.box.x;
        }
        assert(image && image->box.width > 0 && image->box.width < 300);
        assert(std::abs(image->box.height * 2 - image->box.width) < 1);
        assert(side >= image->box.x + image->box.width);
    }
    // M3 A (F5): ::before/::after paint as nodeless text. They
    // never become reading text, and checkpoints restore across them.
    {
        const std::string css = "body{counter-reset:n}p.n::before{counter-increment:n;content:counter(n) \". \";"
                                "color:red}p.a::after{content:\" \\b6\"}div.c::after{content:\"\";display:table;"
                                "clear:both}";
        const auto scene = test.layout("<p class='n'>One</p><p class='n'>Two</p><p class='a'>More</p>"
                                       "<div class='c'><p>Clear</p></div>", 400, {}, css);
        const auto generated = nodeless_text(scene);
        assert(generated.find("1.") != std::string::npos && generated.find("2.") != std::string::npos);
        assert(generated.find("\u00b6") != std::string::npos);
        for (const auto& n : scene.text_nodes) assert(n.text.find("\u00b6") == std::string::npos);
        float one = -1, marker = -1;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text) continue;
            if (!c.text_node && c.text.find("1.") != std::string::npos) marker = c.box.x;
            for (const auto& n : scene.text_nodes)
                if (n.id == c.text_node && n.text == "One") one = c.box.x;
        }
        assert(marker >= 0 && one > marker);

        std::string body;
        for (int i = 0; i < 30; ++i) body += "<p class='n'>Paragraph " + std::to_string(i) + " text</p>";
        Host host;
        PageCursor full(Fixture::source(body, css), "inline.xhtml", 300, 120, host, test.fonts, {});
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (full.next()) if (!full.done()) checkpoints.push_back(full.checkpoint("m3a"));
        const auto expected = full.finish();
        assert(checkpoints.size() >= 3);
        for (const auto& checkpoint : checkpoints) {
            Host again_host;
            PageCursor resumed(Fixture::source(body, css), "inline.xhtml", 300, 120, again_host, test.fonts, {});
            resumed.restore(checkpoint, "m3a");
            const auto again = resumed.finish();
            assert(again.commands.size() == expected.commands.size());
            for (std::size_t i = 0; i < again.commands.size(); ++i)
                assert(again.commands[i].text == expected.commands[i].text &&
                       again.commands[i].text_node == expected.commands[i].text_node);
        }
        // Generated content of a container with block children becomes an
        // anonymous paragraph before (or after) those blocks.
        {
            const auto boxed = test.layout("<section class='s'><p>Inside</p></section>", 400, {},
                                           "section.s::before{content:\"Lead\"}section.s::after{content:\"Tail\"}");
            float lead = -1, inside = -1, tail = -1;
            for (const auto& c : boxed.commands) {
                if (c.kind != CommandKind::Text) continue;
                if (!c.text_node && c.text == "Lead") lead = c.box.y;
                if (!c.text_node && c.text == "Tail") tail = c.box.y;
                if (c.text_node && c.text == "Inside") inside = c.box.y;
            }
            assert(lead >= 0 && inside > lead && tail > inside);
        }
        // An image and text in one generated box.
        const auto mixed = test.layout("<p class='i'>Img</p>", 400, {}, "p.i::before{content:url(a.svg) \" x\"}");
        assert(mixed.warnings.size() <= 1 && !plain_content(mixed) && SceneTextIndex(mixed).find_text("Img").size() == 1 &&
               nodeless_text(mixed).find('x') != std::string::npos);
    }
    // A picture that cannot be read shows its alternative text, which is no
    // text of the book, and the link around it can still be followed.
    {
        const auto shown = [&](const std::string& body, const std::string& css = {}) {
            const auto scene = test.layout(body, 400, {}, css);
            assert(!plain_content(scene));
            return nodeless_text(scene);
        };
        for (const std::string css : {"", "img{width:100%;height:80px;display:block}", ".i{width:1em;height:1em}", ".i{float:left}"}) {
            const auto scene = test.layout("<p>One <img class='i' src='gone.png' alt=' A red  fox '/> two</p>", 400, {}, css);
            assert(nodeless_text(scene).find("fox") != std::string::npos && SceneTextIndex(scene).find_text("fox").empty());
            assert(scene.warnings == std::vector<std::string>{"Missing image: gone.png"});
            // It stands in lines like the text around it.
            for (const auto& c : scene.commands)
                if (c.kind == CommandKind::Text) assert(c.box.height <= 24 && c.box.x >= 0 && c.box.x + c.box.width <= 300);
        }
        assert(shown("<p>A<img src='dot.png' alt='Dot'/>B</p>").empty());
        assert(shown("<p>A<img src='gone.png' alt=''/><img src='gone.png' alt='  '/><img src='gone.png'/>B</p>").empty());
        assert(shown("<p style='display:none'><img src='gone.png' alt='Hidden'/></p><p>B</p>").empty());
        assert(shown("<figure><img src='gone.png' alt='Map'/><figcaption>Caption</figcaption></figure>").find("Map") == 0);
        assert(shown("<table><tr><td><img src='gone.png' alt='Cell'/></td></tr></table>").find("Cell") == 0);
        std::string longest = "<p><img src='gone.png' alt='";
        for (int i = 0; i < 4000; ++i) longest += "\u6587";
        const auto cut = shown(longest + "'/></p>");
        assert(cut.size() > 400 && cut.size() < 500 && cut.ends_with("\u2026"));

        const std::string icon = "<img src='gone.png'/>", note = "<li id='n' class='duokan-footnote-item'>Kept</li>";
        for (const std::string alt : {"", " alt='note'", " alt='The whole text of a note is kept in here by some of the books'"}) {
            const auto scene = test.layout("<p>One<a id='back' href='#n'><img class='i' src='gone.png'" + alt + "/></a> two</p>",
                                           400, {}, ".i{width:1em}");
            assert(scene.links.size() == 1 && scene.links[0].href == "#n");
            const auto& hit = scene.links[0].bounds;
            const auto mark = std::ranges::find_if(scene.commands, [](const auto& c) {
                return c.kind == CommandKind::Text && !c.text_node; });
            assert(mark != scene.commands.end() && mark->text == (alt == " alt='note'" ? "note" : "[*]"));
            assert(hit.x <= mark->box.x && hit.x + hit.width >= mark->box.x + mark->box.width - .01f && hit.height > 0);
            assert(anchor(scene, "back"));
            const auto vertical = test.layout("<p>One<a id='back' href='#n'><img src='gone.png'" + alt + "/></a> two</p>",
                                              400, {}, "html{writing-mode:vertical-rl}");
            assert(!vertical.links.empty() && vertical.links[0].href == "#n" && anchor(vertical, "back"));
        }
        // Words in the link are enough to follow it.
        const auto words = test.layout("<p><a href='#n'>" + icon + "Go</a></p>");
        assert(nodeless_text(words).empty() && words.links.size() == 1);
        // The note itself does not run into the paragraph.
        const auto carried = test.layout("<p>One<a class='duokan-footnote'><img src='gone.png' alt='Its text'/></a></p>");
        assert(nodeless_text(carried) == "[*]" && carried.links.size() == 1 && carried.links[0].footnote);
        const auto target = std::ranges::find(carried.anchors, carried.links[0].href.substr(1), &ElementAnchor::id);
        assert(target != carried.anchors.end() && target->footnote_text == "Its text");
        const auto linked = test.layout("<p>One<a class='duokan-footnote' href='#n'>" + icon + "</a></p><ol>" + note + "</ol>");
        assert(linked.links.size() == 1 && linked.links[0].footnote && linked.links[0].href == "#n");
    }
    // font-variant: small-caps in a font without small capitals: its capitals,
    // reduced, over the same source and on the same lines.
    {
        std::ifstream other(argv[2], std::ios::binary);
        const std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(other), {}};
        const Fixture plain{[face = engine.load_font(data)](std::uint32_t) {
            return FontCascade{{face}, {GlyphFont{"Plain", 0, 400, false, {}}}};
        }};
        struct Part { std::string text, source; float size; std::uint32_t font; Box box; };
        const auto parts = [](const Scene& scene) {
            std::vector<Part> out;
            for (const auto& c : scene.commands) {
                if (c.kind != CommandKind::Text) continue;
                std::string from;
                for (const auto& n : scene.text_nodes)
                    if (n.id == c.text_node) from = n.text.substr(c.source_begin, c.source_end - c.source_begin);
                out.push_back({c.text, from, c.shaped_text->font_size, c.font, c.box});
            }
            return out;
        };
        const auto painted = [&](const Scene& scene) {
            std::string out;
            for (const auto& part : parts(scene)) out += part.text;
            return out;
        };
        const auto size_of = [](const Scene& scene, std::uint32_t font) {
            return std::ranges::find(scene.fonts, font, &FontDefinition::id)->size;
        };
        const std::string css = "b{font-weight:400;font-variant:small-caps}";
        const auto render = [&](const Fixture& in, const std::string& body, const std::string& more = {}) {
            Host host;
            return PageCursor(Fixture::source(body, css + more), "inline.xhtml", 300, 400, host, in.fonts, {}).finish();
        };
        const auto scene = render(plain, "<p><b>Hello 12, don't</b></p><p>Hello</p>");
        bool capital = false, reduced = false;
        for (const auto& part : parts(scene)) {
            assert(part.text.size() == part.source.size());
            if (part.source == "H") capital = part.size == 16 && part.text == "H";
            if (part.source != "ello") continue;
            reduced = part.text == "ELLO";
            assert(std::abs(part.size - 11.2f) < .001f && std::abs(size_of(scene, part.font) - 11.2f) < .001f);
        }
        assert(capital && reduced && painted(scene).starts_with("HELLO 12, DON'THello"));
        // The lines are as high as those of the whole letters.
        const auto lines = render(plain, "<p><b>hello</b></p><p>last</p>"), usual = render(plain, "<p>hello</p><p>last</p>");
        assert(parts(lines).back().box.y == parts(usual).back().box.y);
        assert(parts(lines).back().source == "last" && parts(usual).back().source == "last");

        // A font with its own small capitals keeps them, and synthesis can be refused.
        const auto own = render(test, "<p><b>Hello</b></p>");
        assert(painted(own) == "Hello" && parts(own).size() == 1 && parts(own)[0].size == 16);
        assert(painted(render(plain, "<p><b>Hello</b></p>", "b{font-synthesis:none}")) == "Hello");

        // Together with text-transform, accents, first lines and generated text.
        assert(painted(render(plain, "<p><b>Hello</b></p>", "b{text-transform:uppercase}")) == "HELLO");
        for (const auto& part : parts(render(plain, "<p><b>HELLO</b></p>", "b{text-transform:lowercase}")))
            assert(part.text == "HELLO" && part.size < 12);
        assert(painted(render(plain, "<p><b>été</b></p>")) == "ÉTÉ");
        const auto generated = render(plain, "<p>x</p>", "p::before{content:'Note ';font-variant:small-caps}");
        assert(painted(generated).starts_with("NOTE"));
        const auto first = render(plain, "<p class='f'>one two three four five six seven eight nine ten eleven twelve "
                                         "thirteen fourteen</p>", ".f::first-line{font-variant:small-caps}");
        assert(painted(first).starts_with("ONE TWO") && painted(first).ends_with("fourteen"));

        // Words divide only where whole ones may, never between the two sizes.
        const auto narrow = render(plain, "<p lang='en'><b>Extraordinarily</b></p>", "p{width:60px;hyphens:auto}");
        const auto pieces = parts(narrow);
        assert(pieces[0].source == "E" && pieces[1].box.y == pieces[0].box.y);

        // Quotes of Latin words are proportional, those of ideographs keep their square.
        const auto quote_width = [&](const std::string& body) {
            for (const auto& c : render(plain, "<p lang='zh'>" + body + "</p>").commands)
                if (c.kind == CommandKind::Text) for (const auto& run : c.shaped_text->runs)
                    for (const auto& glyph : run.glyphs)
                        if (const auto from = c.text.find("“"); from != std::string::npos &&
                            glyph.source_begin == c.source_begin + from) return glyph.x_advance;
            return -1.f;
        };
        const auto latin = quote_width("say “no” now"), square = quote_width("中“文”中");
        assert(latin > 0 && latin < 8 && square == 16);
        assert(quote_width("中!“") == 16 && quote_width("so!“") == latin && quote_width("“?” no") == latin);

        // A checkpoint holds them, and the rest continues as if never stopped.
        std::string body;
        for (int i = 0; i < 30; ++i) body += "<p><b>Élan and Hello " + std::to_string(i) + "</b></p>";
        const auto cursor = [&](Host& host) {
            return PageCursor(Fixture::source(body, css), "inline.xhtml", 300, 120, host, plain.fonts, {});
        };
        Host host, again;
        auto full = cursor(host);
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (full.next()) if (!full.done()) checkpoints.push_back(full.checkpoint("small"));
        const auto expected = serialize_scene(full.finish());
        assert(checkpoints.size() >= 3);
        auto resumed = cursor(again);
        resumed.restore(checkpoints[1], "small");
        assert(serialize_scene(resumed.finish()) == expected);
    }
    // text-transform reaches letters beyond ASCII whose other case is as long.
    {
        const auto painted = [&](const std::string& text, const std::string& transform) {
            std::string out;
            for (const auto& c : test.layout("<p>" + text + "</p>", 400, {}, "p{text-transform:" + transform + "}").commands)
                if (c.kind == CommandKind::Text) out += c.text;
            return out;
        };
        assert(painted("àÿœžſßı", "uppercase") == "ÀŸŒŽſßı");
        assert(painted("ÀŸŒŽÐ×", "lowercase") == "àÿœžð×");
        assert(painted("λόγος", "uppercase") == "ΛΌΓΟΣ" && painted("ΛΌΓΟ", "lowercase") == "λόγο");
        assert(painted("ёжик ўзбек ґ", "uppercase") == "ЁЖИК ЎЗБЕК Ґ" && painted("ЁЖ", "lowercase") == "ёж");
        assert(painted("élan vital", "capitalize") == "Élan Vital");
        // Two cells with one text and different transforms have different widths.
        const auto table = [&](const std::string& style) {
            const auto scene = test.layout("<table><tr><td>iiiiiiiiii</td></tr></table><table><tr><td" + style +
                                           ">iiiiiiiiii</td><td id='n'>next</td></tr></table>", 400, {}, "td{padding:0}");
            float x = 0;
            for (const auto& c : scene.commands) if (c.kind == CommandKind::Text && c.text == "next") x = c.box.x;
            return x;
        };
        assert(table(" style='text-transform:uppercase'") > table("") + 5);
    }
    // Quotes, counters and other generated text.
    {
        const auto painted = [&](const std::string& body, const std::string& css = {}) {
            std::string out;
            for (const auto& c : test.layout(body, 400, {}, css).commands) if (c.kind == CommandKind::Text) out += c.text;
            return out;
        };
        // The marks follow the language and the depth, and authors can change or drop them.
        const std::string nested = "<q>a<q>b</q></q>";
        assert(painted("<p>" + nested + "</p>") == "“a‘b’”");
        assert(painted("<p lang='de-AT'>" + nested + "</p>") == "„a‚b‘“");
        assert(painted("<p lang='ja'>" + nested + "</p>") == "「a『b』」");
        assert(painted("<p>" + nested + nested + "</p>", "p{quotes:'<' '>' '[' ']'}") == "<a[b]><a[b]>");
        assert(painted("<p>" + nested + "</p>", "q{quotes:none}") == "ab");
        assert(painted("<p>" + nested + "</p>", "q::before,q::after{content:none}") == "ab");
        assert(painted("<p>" + nested + "</p>", "q::before,q::after{content:''}") == "ab");
        assert(painted("<p class='o'>a</p><p class='o e'>b</p>",
                       ".o::before{content:open-quote}.o::after{content:no-close-quote}.e::after{content:close-quote}") == "“a“b”");
        // They are no text of the book.
        for (const auto& n : test.layout("<p>" + nested + "</p>").text_nodes) assert(n.text.find("“") == std::string::npos);

        // Styles of counters; several rules and a reset count one element once.
        assert(painted("<h2>a</h2><h2 class='x'>b</h2>", "body{counter-reset:s 3}h2{counter-increment:s}h2.x{counter-increment:s}"
                       "h2::before{content:counter(s, upper-roman) '/' counter(s,lower-alpha) ' '}") == "IV/d aV/e b");
        assert(painted("<h2>a</h2>", "h2{counter-reset:s 4;counter-increment:s 2}h2::before{content:counter(s)}") == "6a");
        assert(painted("<p>a</p><p>b</p>", "p::before{counter-increment:s -2;content:counter(s)}") == "-2a-2b");
        assert(painted("<div><p>a</p><p style='display:none'>x</p><p>b</p></div>",
                       "div{counter-reset:s}p{counter-increment:s}p::before{content:counter(s)}") == "1a2b");
        assert(painted("<ol><li>a<ol><li>b</li><li>c</li></ol></li><li>d</li></ol>",
                       "ol{list-style:none;counter-reset:i}li{counter-increment:i}li::before{content:counters(i,'.') ' '}") ==
               "1 a1.1 b1.2 c2 d");
        std::string repeated;
        for (int i = 0; i < 1000; ++i) repeated += " counter(s) '中–'";
        assert(painted("<p>a</p>", "p::before{content:" + repeated + "}").size() == 7001);
        // What cannot be generated leaves the simpler declaration before it in force.
        assert(painted("<p>a</p>", "p::before{content:'x';content:element(y)}") == "xa");
        assert(painted("<p title='T'>a</p>", "p::before{content:attr(title) '!' / 'alt'}") == "T!a");

        // Generated boxes do not count as elements.
        const auto colored = [&](const std::string& body, const std::string& css, std::string_view word) {
            for (const auto& c : test.layout(body, 400, {}, css).commands)
                if (c.kind == CommandKind::Text && c.text == word) return c.color != 0xff000000;
            return false;
        };
        assert(colored("<div><p>a</p></div>", "div::before{content:'x'}p:first-child{color:red}", "a"));
        assert(colored("<div><p>a</p></div>", "div::after{content:'x'}p:only-child{color:red}", "a"));
        assert(!colored("<p>a</p>", "p::before{content:'x'}*{color:black}p + p{color:red}", "a"));

        // @supports and @layer.
        const auto applies = [&](const std::string& rule) { return colored("<p>a</p>", rule + "{p{color:red}}", "a"); };
        assert(applies("@supports (display: block)") && !applies("@supports (display: nonsense)"));
        assert(!applies("@supports not (display: block)") && applies("@supports not (unknown: 1)"));
        assert(applies("@supports (color: red) and (selector(::before))") && !applies("@supports selector(::marker)"));
        assert(applies("@supports (unknown: 1) or ((color: red) and (not (unknown: 1)))"));
        assert(!applies("@supports (color: red) and (color: blue) or (color: red)"));
        assert(applies("@layer base") && applies("@media all{@supports (color: red){p{color:red}}}@layer x"));

        // epub:switch shows one branch.
        const std::string svg = "http://www.w3.org/2000/svg", other = "http://www.xml-cml.org/schema";
        const auto choice = [&](const std::string& space, const std::string& next) {
            return painted("<p><epub:switch><epub:case required-namespace='" + space + "'>a</epub:case><epub:case required-namespace='" +
                           next + "'>b</epub:case><epub:default>c</epub:default></epub:switch></p>");
        };
        assert(choice(other, other) == "c" && choice(svg, other) == "a" && choice(other, svg) == "b" && choice(svg, svg) == "a");

        // Defaults of HTML.
        assert(painted("<dialog>x</dialog><dialog open=''>y</dialog>") == "y");
        const auto first_letter_x = [&](const std::string& body) {
            for (const auto& c : test.layout(body).commands)
                if (c.kind == CommandKind::Text) for (const auto& run : c.shaped_text->runs)
                    for (const auto& glyph : run.glyphs) if (glyph.source_begin == 0) return c.box.x + glyph.x;
            return -1.f;
        };
        assert(first_letter_x("<p><bdo dir='rtl'>abc</bdo></p>") > first_letter_x("<p>abc</p>") + 5);
        // Figures of the font's choice.
        const auto figures = [&](const std::string& css) {
            std::vector<std::uint32_t> ids;
            for (const auto& c : test.layout("<p>1984</p>", 400, {}, css).commands)
                if (c.kind == CommandKind::Text) for (const auto& run : c.shaped_text->runs)
                    for (const auto& glyph : run.glyphs) ids.push_back(glyph.id);
            return ids;
        };
        const auto usual = figures("");
        assert(usual.size() == 4 && figures("p{font-variant-numeric:oldstyle-nums}") != usual);
        assert(figures("p{font-variant-numeric:oldstyle-nums lining-nums}") == usual);
    }
    // calc(), min(), max() and clamp().
    {
        const auto fill = [&](const std::string& style, const std::string& around = {}) {
            const auto scene = test.layout("<div style='" + around + "'><div style='background:#f00;" + style + "'>x</div></div>", 400,
                                           {}, "body{margin:0}");
            for (const auto& c : scene.commands) if (c.kind == CommandKind::Fill && c.color == 0xffff0000) return c.box;
            return Box{};
        };
        const auto near = [](float a, float b) { return std::abs(a - b) < .1f; };
        const float full = fill("").width;
        assert(full > 200);
        assert(near(fill("width:calc(100% - 50px)").width, full - 50));
        assert(near(fill("width:calc((2em + 10px) * 2 - 1em / 2)").width, 76));
        assert(near(fill("width:min(50%, 1000px)").width, full / 2) && near(fill("width:max(50%, 10px)").width, full / 2));
        assert(near(fill("width:clamp(100px, 1%, 200px)").width, 100) && near(fill("width:clamp(100px, 90%, 120px)").width, 120));
        assert(near(fill("width:calc(100% - min(50px, 5em))").width, full - 50));
        assert(near(fill("width:calc(var(--w) * 2)", "--w:30px").width, 60));
        assert(near(fill("margin-left:calc(10% + 5px)").x - fill("").x, full / 10 + 5));
        // The font size of the parent, then the element's own.
        assert(near(fill("font-size:calc(1em + 50%);width:2em").width, 48));
        assert(near(fill("font-size:calc(50% + 4px);width:calc(1em * 3)").width, 36));
        // What is wrong is dropped: operators without spaces, mixed kinds, a division by nothing.
        for (const char* wrong : {"calc(100px+50px)", "calc(10px + 2)", "calc(10px * 2px)", "calc(10px / 0)", "calc()", "clamp(1px, 2px)",
                                  "calc(10px 5px)", "calc(10px +)"})
            assert(near(fill(std::string("width:60px;width:") + wrong).width, 60));
        assert(near(fill("width:60px;width:" + [] {
            std::string deep(200, '(');
            return "calc" + deep + "10px" + std::string(200, ')');
        }()).width, 60));
        // A box is never narrower than nothing.
        fill("width:calc(10px - 100%)");
        fill("padding-left:calc(10px - 2em)");
    }
    // Attributes of old pages and MOBI.
    {
        const auto word = [&](const std::string& body, std::string_view text, const std::string& css = {}) {
            for (const auto& c : test.layout(body, 400, {}, css).commands)
                if (c.kind == CommandKind::Text && c.text.starts_with(text)) return c;
            assert(false);
            return Command{};
        };
        const auto x = [&](const std::string& body, const std::string& css = {}) { return word(body, "Word", css).box.x; };
        const float left = x("<h2>Word</h2>"), middle = x("<h2 style='text-align:center'>Word</h2>");
        assert(middle > left + 50);
        assert(x("<h2 align='center'>Word</h2>") == middle && x("<h2 align='MIDDLE'>Word</h2>") == middle);
        assert(x("<h2 align='right'>Word</h2>") > middle && x("<h2 align='center'>Word</h2>", "h2{text-align:left}") == left);
        assert(x("<center><table><tr><td>Word</td></tr></table></center>") > x("<table><tr><td>Word</td></tr></table>") + 50);
        assert(std::abs(x("<table cellpadding='10'><tr><td>Word</td></tr></table>") -
                        x("<table><tr><td style='padding:10px'>Word</td></tr></table>")) < .01f);
        assert(x("<table cellpadding='10'><tr><td>Word</td></tr></table>", "td{padding:0}") ==
               x("<table><tr><td>Word</td></tr></table>", "td{padding:0}"));
        const float plain = x("<p>Word</p>");
        assert(x("<p width='2em'>Word</p>") == plain + 32 && x("<p width='200'>Word</p>") == plain);
        assert(word("<p>a</p><div height='3em'>Word</div>", "Word").box.y == word("<p>a</p><div>Word</div>", "Word").box.y + 48);
        assert(word("<body text='#ff0000'><p>Word</p></body>", "Word").color == 0xffff0000);

        const auto rule = [&](const std::string& attributes) {
            Box all{1e9f, 1e9f, 0, 0};
            for (const auto& c : test.layout("<hr " + attributes + "/>", 400, {}, "body{margin:0}").commands) {
                if (!(c.box.width > 0)) continue;
                all = {std::min(all.x, c.box.x), std::min(all.y, c.box.y), std::max(all.width, c.box.width), all.height + c.box.height};
            }
            return all;
        };
        const auto usual = rule("");
        assert(std::abs(rule("width='50%'").width - usual.width / 2) < 3 && rule("width='50%'").x > usual.x + 50);
        assert(rule("width='100' align='left'").x == usual.x);
        assert(rule("size='7' color='red'").height == 7);
        assert(std::ranges::any_of(test.layout("<hr color='red'/>").commands, [](const auto& c) { return c.color == 0xffff0000; }));

        const auto picture = [&](const std::string& attributes) {
            for (const auto& c : test.layout("<p>a<img src='dot.png' " + attributes + "/>b</p>", 400).commands)
                if (c.kind == CommandKind::Image) return c.box;
            return Box{};
        };
        assert(picture("hspace='7'").x == picture("").x + 7 && picture("border='3'").x == picture("").x + 3);
        // The text stands higher beside the middle of a tall picture than at its foot.
        assert(word("<p>Word<img src='dot.png' height='60' align='middle'/></p>", "Word").box.y <
               word("<p>Word<img src='dot.png' height='60'/></p>", "Word").box.y - 10);

        const auto pages = test.layout("<p>One</p><mbp:pagebreak/><p>Word</p>").height;
        assert(pages > test.layout("<p>One</p><p>Word</p>").height);
    }
    // object-fit keeps the proportions of a picture (dot.png is square or not, but never 5 to 1).
    {
        const auto fitted = [&](const std::string& fit) {
            for (const auto& c : test.layout("<p><img src='dot.png' style='width:100px;height:20px;object-fit:" + fit + "'/></p>").commands)
                if (c.kind == CommandKind::Image || c.kind == CommandKind::ImageSlice) return c;
            assert(false);
            return Command{};
        };
        const auto whole = fitted("fill"), contained = fitted("contain"), covering = fitted("cover");
        assert(whole.box.width == 100 && whole.box.height == 20);
        assert(contained.kind == CommandKind::Image && contained.box.height == 20 && contained.box.width < 100);
        assert(std::abs(contained.box.x + contained.box.width / 2 - whole.box.x - 50) < .01f);
        assert(covering.kind == CommandKind::ImageSlice && covering.box.width == 100 && covering.box.height == 20);
        assert(covering.image_source.width == 1 && covering.image_source.height < 1);
        // The part shown has the proportions of the box.
        const float ratio = contained.box.width / contained.box.height;
        assert(std::abs(ratio / covering.image_source.height - 5) < .01f);
    }
    // The last line, balanced lines, capitals as small capitals, and :where().
    {
        const auto lines = [&](const std::string& style, const std::string& text = "one two three four five six seven eight nine ten eleven") {
            std::map<float, std::pair<float, float>> out;
            for (const auto& c : test.layout("<p style='width:200px;" + style + "'>" + text + "</p>", 400).commands)
                if (c.kind == CommandKind::Text) {
                    auto [at, fresh] = out.try_emplace(c.box.y, c.box.x, c.box.x + c.box.width);
                    if (!fresh) at->second = {std::min(at->second.first, c.box.x), std::max(at->second.second, c.box.x + c.box.width)};
                }
            return out;
        };
        const auto usual = lines("");
        const auto last = [](const auto& all) { return all.rbegin()->second; };
        assert(usual.size() >= 2 && last(lines("text-align-last:right")).second > last(usual).second + 5);
        assert(lines("text-align-last:right").begin()->second.first == usual.begin()->second.first);
        assert(std::abs(last(lines("text-align-last:justify")).second - (last(usual).first + 200)) < 1);
        assert(lines("text-align-last:justify").begin()->second == usual.begin()->second);
        const auto even = lines("text-wrap:balance", "one two three four five six seven eight");
        const auto ragged = lines("", "one two three four five six seven eight");
        const auto spread = [](const auto& all) {
            float least = 1e9f, most = 0;
            for (const auto& [y, ends] : all) least = std::min(least, ends.second - ends.first), most = std::max(most, ends.second - ends.first);
            return most - least;
        };
        assert(even.size() == ragged.size() && even.size() > 1 && spread(even) < spread(ragged));

        const auto sizes = [&](const std::string& variant) {
            std::set<float> out;
            for (const auto& c : test.layout("<p style='font-variant-caps:" + variant + "'>ABC</p>").commands)
                if (c.kind == CommandKind::Text) out.insert(c.box.width);
            return *out.begin();
        };
        assert(sizes("all-small-caps") < sizes("small-caps") && sizes("small-caps") == sizes("normal"));

        const auto color = [&](const std::string& css) {
            for (const auto& c : test.layout("<p class='a'>x</p>", 400, {}, css).commands) if (c.kind == CommandKind::Text) return c.color;
            return 0u;
        };
        assert(color(":where(.a, #b){color:#ff0000}") == 0xffff0000);
        assert(color("p{color:#0000ff}:where(p.a){color:#ff0000}") == 0xff0000ff);
    }
    return 0;
}
