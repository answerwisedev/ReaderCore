#include "book/core/reader.h"
#include "book/core/html_scene_cache.h"
#include "book/core/html_interaction.h"
#include "book/core/html_pagination.h"
#include "book/core/text_engine.h"
#include "layout_observation.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::UnicodeRange;
using bookcore::WritingMode;

struct Cancelled {};

struct TestPlatform : Platform {
    std::uint32_t next_id = 1;
    bool cancelled = false;
    void check_cancelled() const override { if (cancelled) throw Cancelled{}; }
    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {next_id++, size * 0.8f, size * 0.2f, size * 0.5f, size * 0.5f};
    }
    float measure(const std::string& text, std::uint32_t) override {
        return static_cast<float>(text.size()) * 8.f;
    }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0, 0, 64, 64}; }
};

} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    assert(file);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const FontResolver resolve = [&](std::uint32_t) {
        return FontCascade{{face}, {GlyphFont{"FieldJP", 0, 400, false, {}}}};
    };

    {
        namespace api = bookcore::reader;
        TestPlatform host;
        api::Options options;
        bool called = false;
        options.fonts = [&](uint32_t id,const Scene& seed) {
            called = true;
            assert(!seed.text_nodes.empty());
            return resolve(id);
        };
        const auto plain = api::layout("<style>.unused{writing-mode:vertical-rl}body{column-count:2}</style>"
            "<body><p>plain</p><div style='display:none'><math><mi>x</mi></math></div></body>",
            "plain.xhtml",300,480,host,options);
        assert(called && !plain.diagnostics.needs_fonts);
        assert(plain.diagnostics.requested.columns && !plain.diagnostics.requested.math);
        // Text nodes keep default column properties; ordinary text must not
        // report a multi-column request (regression: every text node did).
        // Test the computed style, including hidden ancestors and CSS overrides.
        struct ColumnCase { const char* markup; bool expected; };
        constexpr ColumnCase column_cases[] = {
            {"<body><p></p></body>", false},
            {"<body><p>plain English text</p></body>", false},
            {"<body><p>普通中文正文</p></body>", false},
            {"<p>前文 <em>inline</em> 后文</p>", false},
            {"<style>.unused{column-count:2}</style><p>plain</p>", false},
            {"<div style='display:none'><section style='column-width:8em'>hidden</section></div>"
             "<p>visible</p>", false},
            {"<style>section{column-count:2;column-width:10em}</style>"
             "<section style='column-count:auto;column-width:auto'>single</section>", false},
            {"<body><div style='column-count:2'><p>a</p><p>b</p></div></body>", true},
            {"<body style='column-width:10em'><p>a</p></body>", true},
            {"<style>.newspaper{column-count:2}</style><p>lead</p>"
             "<section class='newspaper'><p>body</p></section>", true},
        };
        for (const auto& [markup, expected] : column_cases) {
            bookcore::test::observation = {};
            const auto page = api::layout(markup, "columns.xhtml", 300, 480, host, options);
            assert(bookcore::test::observation.chapters == 1);
            const auto& diag = page.diagnostics;
            assert(diag.requested.columns == expected);
            assert(!diag.requested.needs_faces() && !diag.needs_fonts);
        }
        const std::string doc = "<style>html,body{writing-mode:vertical-lr}</style><body><p>春</p></body>";
        const auto pending = api::layout(doc,"vertical.xhtml",300,480,host);
        assert(pending.diagnostics.needs_fonts && pending.diagnostics.requested.vertical_lr);
        assert(!pending.diagnostics.requested.columns);
        const auto vertical = api::layout(doc,"vertical.xhtml",300,480,host,options);
        assert(!vertical.diagnostics.needs_fonts);
        // Without faces the provisional page is horizontal and still readable.
        assert(SceneTextIndex(pending.scene).find_text("春").size() == 1);
        // A font callback that throws UnsupportedLayout reports a font supply
        // failure; the scene is provisional and is not previewed.
        options.fonts = [](uint32_t,const Scene&) -> FontCascade { throw UnsupportedLayout("no font"); };
        bool previewed = false;
        options.preview = [&](const Scene&) { previewed = true; };
        options.top = 0; options.bottom = 480;
        bookcore::test::observation = {};
        const auto supply = api::layout(doc,"vertical.xhtml",300,480,host,options);
        assert(supply.diagnostics.needs_fonts && supply.diagnostics.font_error == "no font");
        assert(!previewed);
        options.preview = {};
    }

    {
        TestPlatform host;
        bookcore::reader::Options options;
        options.project_fixed = true;
        options.fixed_media = "application/xhtml+xml";
        bookcore::test::observation = {};
        const auto projected = bookcore::reader::layout(
            "<html><head><meta name='viewport' content='width=600,height=400'/></head>"
            "<body><a href='next.xhtml'>next</a></body></html>","page.xhtml",300,400,host,options);
        assert(projected.diagnostics.fixed && !projected.diagnostics.needs_fonts);
        assert(bookcore::test::observation.fixed_pages == 1 && bookcore::test::observation.chapters == 0);
        assert(!projected.placement && projected.scene.width==300 && projected.scene.height==400);
        assert(!projected.scene.links.empty() && projected.scene.links.front().bounds.y>=100);
    }
    // M3 D: a fixed page is laid out on the author's canvas.
    {
        namespace api = bookcore::reader;
        TestPlatform host;
        api::Options options;
        options.fixed_media = "application/xhtml+xml";
        options.fonts = [&](uint32_t id,const Scene& seed) { assert(!seed.text_nodes.empty()); return resolve(id); };
        const auto page = [&](const std::string& style, const std::string& body) {
            bookcore::test::observation = {};
            return api::layout("<html><head><meta name='viewport' content='width=600,height=400'/><style>"
                "body{margin:0;background:#eeeeee}" + style + "</style></head><body>" + body + "</body></html>",
                "page.xhtml",600,400,host,options);
        };
        const auto exact = [&](const api::Page& p) {
            return p.diagnostics.fixed && p.diagnostics.items.empty() &&
                   p.scene.width == 600 && p.scene.height == 400 && p.scene.fragmentation_breaks.size() == 2 &&
                   p.scene.fragmentation_breaks.back().y == 400;
        };
        std::string rows;
        for (int i = 0; i < 40; ++i) rows += "<p>row</p>";
        auto p = page("p{margin:0;position:absolute;left:25%;top:100px;width:200px}",
                      "<p id='a'><a href='next.xhtml'>next</a></p>"
                      "<div style='position:absolute;left:590px;top:380px;width:90px'><a href='edge.xhtml'>edge</a></div>"
                      "<div style='position:absolute;left:20px;top:900px'><a href='out.xhtml'>out</a></div>");
        assert(exact(p) && p.placement && p.scene.anchors.front().bounds.x == 150);
        assert(p.scene.links.size() == 2);  // the link beyond the canvas is gone
        for (const auto& link : p.scene.links)
            assert(link.bounds.x + link.bounds.width <= 600 && link.bounds.y + link.bounds.height <= 400);
        // Overflow neither adds a page nor grows the canvas or its background.
        p = page("p{height:30px;margin:0;break-after:page}", rows);
        assert(exact(p));
        const auto fill = std::ranges::find(p.scene.commands, CommandKind::Fill, &Command::kind);
        assert(fill != p.scene.commands.end() && fill->box.width == 600 && fill->box.height == 400);
        assert(exact(page("body{writing-mode:vertical-rl}", rows)));
        assert(exact(page("p{position:absolute;left:9px;top:9px;width:60px;height:60px;overflow:hidden;"
                           "border-radius:50%;opacity:.5;background:#ff7756;margin:0}", "<p>disc</p>")));
        // What is not laid out exactly is reported, never dropped.
        for (const auto* style : {"p{overflow:hidden;height:9px}", "p{opacity:.5}", "p{max-width:90px}",
                                  "div{height:50px}p{height:50%}"})
            assert(exact(page(style, "<div><p>text</p></div>")));
        for (const auto* style : {"p{overflow:hidden;height:9px}"}) {
            p = page(style, "<div style='position:absolute'><p>text</p></div>");
            assert(!p.diagnostics.items.empty() && p.scene.width == 600 && p.scene.height == 400);
            assert(SceneTextIndex(p.scene).find_text("text").size() == 1);
        }
        options.fonts = [](uint32_t,const Scene&) -> FontCascade { throw UnsupportedLayout("no font"); };
        p = page("", "<p>text</p>");
        assert(!p.diagnostics.needs_fonts && SceneTextIndex(p.scene).find_text("text").size() == 1);
    }
    // Vertical text with ruby and backgrounds.
    {
        TestPlatform host;
        const std::string doc =
            "<style>html{writing-mode:vertical-rl}body,p{margin:0;font:16px/22px serif;background:#fafafa}</style>"
            "<body><p>縦組<ruby>春<rt>はる</rt></ruby>の朝</p></body>";
        const auto res = layout_chapter(doc, "v.xhtml", 240, 240, host, resolve);
        assert(res.diagnostics.writing_mode == WritingMode::VerticalRl);
        assert(!res.scene.commands.empty());

        TestPlatform first, second;
        // Hosts scroll downwards: vertical chapters stay pages, one below the other.
        bookcore::reader::Options options;
        options.fonts = [&](std::uint32_t id, const Scene&) { return resolve(id); };
        std::string text;
        for (int i = 0; i < 40; ++i) text += "<p>縦組の朝</p>";
        const auto paged = bookcore::reader::layout("<style>html{writing-mode:vertical-rl}</style>" + text, "v.xhtml",
                                                    240, 240, first, options);
        options.continuous = true;
        std::size_t previews = 0;
        options.bottom = 240;
        options.preview = [&](const Scene& page) {
            ++previews;
            assert(page.height == 240);
        };
        const auto scrolled = bookcore::reader::layout("<style>html{writing-mode:vertical-rl}</style>" + text, "v.xhtml",
                                                       240, 240, second, options);
        assert(previews == 1);
        assert(paged.scene.width == 240 && paged.scene.height > 240);
        assert(serialize_scene(paged.scene) == serialize_scene(scrolled.scene));
    }

    // A chapter's background covers all of it when scrolling. A fixed one
    // stays on the screen, and appears on every page.
    for (const bool fixed : {false, true}) {
        TestPlatform host;
        const std::string source = "<style>body{margin:0;background:#fff linear-gradient(red,blue) no-repeat;"
            "background-size:240px 200px" + std::string(fixed ? ";background-attachment:fixed" : "") +
            "}</style><body><p>One</p><div style='height:900px'></div><p>Two</p></body>";
        const auto flowing = layout(source, "bg.xhtml", 240, 240, host);
        const auto clip = std::ranges::find(flowing.commands, CommandKind::Clip, &Command::kind);
        assert(clip != flowing.commands.end() && clip->box.height == flowing.height && !clip->viewport_fixed);
        assert(std::ranges::count(flowing.commands, CommandKind::LinearGradient, &Command::kind) == 1);
        const auto paint = std::ranges::find(flowing.commands, CommandKind::LinearGradient, &Command::kind);
        assert(paint->viewport_fixed == fixed && paint->box == (Box{0, 0, 240, 200}));
        const auto pages = layout_chapter(source, "bg.xhtml", 240, 240, host, resolve).scene;
        const auto count = std::ranges::count(pages.commands, CommandKind::LinearGradient, &Command::kind);
        assert(count == (fixed ? static_cast<int>(pages.height / 240) : 1));
        assert(std::ranges::none_of(pages.commands, &Command::viewport_fixed));
        // Tiles put behind a formula later keep its command range.
        const auto math = layout("<style>body{margin:0;background:linear-gradient(red,blue) 0 0/60px 60px}</style>"
            "<body><p>One</p><div style='height:900px'></div><math><mfrac><mi>x</mi><mn>2</mn></mfrac></math></body>",
            "bg.xhtml", 240, 240, host);
        for (const auto& formula : math.math)
            for (auto i = formula.nodes[0].command_begin; i < formula.nodes[0].command_end; ++i)
                assert(math.commands.at(i).kind != CommandKind::LinearGradient);
    }

    // A box in a table cell keeps its own width and insets, whatever width
    // the cell gets; so does a table or a scrolling box within them.
    {
        TestPlatform host;
        const auto cell = layout("<style>body,td{margin:0;padding:0}table{border-spacing:0}</style><body><table><tr>"
            "<td style='width:200px'><div style='width:90px;background:#010203'>a</div>"
            "<div style='width:90px;margin:0 auto;background:#040506'>b</div>"
            "<div style='width:80px;overflow-x:auto;white-space:nowrap'>one two three four five six seven eight</div>"
            "<div style='padding:7px 20px 9px 30px'><table><tr><td style='background:#070809'>c</td></tr></table></div>"
            "</td><td style='background:#0a0b0c'>d</td></tr></table></body>", "cell.xhtml", 360, 600, host);
        const auto filled = [&](std::uint32_t color) {
            const auto it = std::ranges::find_if(cell.commands, [&](const Command& c) {
                return c.kind == CommandKind::Fill && (c.color & 0xffffff) == color; });
            assert(it != cell.commands.end());
            return it->box;
        };
        assert(filled(0x010203).x == 0 && filled(0x010203).width == 90);
        assert(filled(0x040506).x == 55 && filled(0x040506).width == 90);
        assert(filled(0x070809).x == 30 && filled(0x0a0b0c).x == 200);
        assert(cell.horizontal_scroll_regions.size() == 1);
        const auto& region = cell.horizontal_scroll_regions.front();
        assert(std::abs(region.viewport.width - 80) < .01f && region.content_width > 80);
        assert(filled(0x070809).y == region.viewport.y + region.viewport.height + 7);
    }

    // An annotation uses the room between lines first, and reaches over the
    // ideographs beside its base. The base stays on the line's baseline.
    {
        TestPlatform host;
        const auto text = [](const Scene& s, std::string_view w) { return std::ranges::find(s.commands, w, &Command::text)->box; };
        const std::string style = "<style>body,p{margin:0;font-size:20px;line-height:40px}rt{font-size:10px}</style>";
        const auto plain = layout(style + "<body><p>前字後</p><p>末</p></body>", "r.xhtml", 360, 600, host);
        const auto noted = layout(style + "<body><p>前<ruby>字<rt>かなかなかな</rt></ruby>後</p><p>末</p></body>", "r.xhtml", 360, 600, host);
        const auto tight = layout(style + "<body><p style='line-height:20px'>前<ruby>字<rt>かな</rt></ruby>後</p><p>末</p></body>",
                                  "r.xhtml", 360, 600, host);
        const auto apart = layout(style + "<body><p style='ruby-overhang:none'>前<ruby>字<rt>かなかなかな</rt></ruby>後</p></body>",
                                  "r.xhtml", 360, 600, host);
        const auto first = std::ranges::find(plain.commands, CommandKind::Text, &Command::kind)->box;
        assert(std::abs(text(noted, "字").y - first.y) < .01f && std::abs(text(noted, "末").y - text(plain, "末").y) < .01f);
        assert(std::abs(text(tight, "字").y - 10) < .01f);
        assert(std::abs(text(apart, "後").x - text(noted, "後").x - 10) < .01f);
    }

    // The anchor of an inline element covers its border box on every line,
    // and its background is one piece per line, whatever is inside.
    {
        TestPlatform host;
        const auto scene = layout("<style>body,p{margin:0}</style><body><p>ab <span id='s' style='padding:2px 5px;"
            "border:1px solid;background:#010203'>cd<b style='color:red'>ef</b>gh</span> ij</p>"
            "<p style='width:60px'>k <i id='long'>lm no pq rs tu vw</i></p></body>", "box.xhtml", 360, 600, host);
        const auto text = [&](std::string_view s) {
            const auto it = std::ranges::find(scene.commands, s, &Command::text);
            assert(it != scene.commands.end());
            return it->box;
        };
        const auto bounds = [&](std::string_view id) {
            return std::ranges::find(scene.anchors, id, &ElementAnchor::id)->bounds;
        };
        const auto a = text("cd"), z = text("gh"), s = bounds("s");
        assert(std::abs(s.x - (a.x - 6)) < .01f && std::abs(s.x + s.width - (z.x + z.width + 6)) < .01f);
        assert(std::ranges::count_if(scene.commands, [](const Command& c) {
            return c.kind == CommandKind::Fill && (c.color & 0xffffff) == 0x010203; }) == 1);
        const auto l = bounds("long");
        assert(l.y <= text("lm").y && l.y + l.height >= text("vw").y + text("vw").height && text("vw").y > text("lm").y);
    }

    // Old books name link targets with <a name>, between blocks and in lines.
    {
        TestPlatform host;
        const auto res = layout_chapter("<body><p>One</p><a name='gap'></a><p>Two</p><p>Th<a name='inline'></a>ree</p>"
                                        "<a name='named' id='own'></a><p>Four</p><a name='last'></a></body>",
                                        "names.xhtml", 240, 240, host, resolve);
        for (const auto* id : {"gap", "inline", "own", "last"})
            assert(std::ranges::count(res.scene.anchors, id, &ElementAnchor::id) == 1);
        assert(std::ranges::count(res.scene.anchors, "named", &ElementAnchor::id) == 0);
    }

    // Positioned prose, also inside another positioned box, keeps its text.
    for (const std::string body : {"<p style='position:absolute;top:10px;left:10px'>Badge</p><p>Body line</p>",
                                   "<div style='position:absolute'><div><p style='position:absolute;top:0'>Badge</p>"
                                   "<p>Body line</p></div></div>"}) {
        TestPlatform host;
        const auto res = layout_chapter("<style>body,p{margin:0;font:16px/20px serif}</style><body>" + body + "</body>",
                                        "abs.xhtml", 240, 240, host, resolve);
        const SceneTextIndex idx(res.scene);
        assert(idx.find_text("Badge").size() == 1 && idx.find_text("Body line").size() == 1);
    }

    // Content that cannot be laid out as styled is shown plainly: its text,
    // lines, links and images stay, the rest of the chapter is untouched and
    // the reader is told once. No element rejects a chapter.
    {
        TestPlatform host;
        const auto res = layout_chapter("<body><p>Before</p><table><tr><td><ul><li>Inner <a href='#z'>link</a></li>"
            "<li>Second</li></ul><img src='a.png'/></td></tr></table><p>Say <meter>Press</meter> now</p>"
            "<p id='z'>After</p></body>", "plain.xhtml", 300, 300, host, resolve);
        const SceneTextIndex idx(res.scene);
        for (const auto* text : {"Before", "Inner", "Second", "Say", "Press", "now", "After"})
            assert(idx.find_text(text).size() == 1);
        assert(res.scene.links.size() == 1);
        assert(std::ranges::count(res.scene.commands, CommandKind::Image, &Command::kind) == 1);
        const auto notes = std::ranges::count_if(res.diagnostics.items, [](const auto& d) {
            return d.message.find("shown as plain content") != std::string::npos; });
        assert(notes >= 1 && notes <= 2);
    }

    // Without faces the host measures and draws horizontal text. The lines
    // are the same kind of lines: justified, linked, selectable, in pages.
    {
        TestPlatform host;
        std::string body = "<style>body,p{margin:0;font:16px/20px serif}p{text-align:justify}</style><p>";
        for (int i = 0; i < 200; ++i) body += "word ";
        body += "<a href='#x'>linked</a></p><p id='x'>他说：「好。」然后</p>";
        const auto res = layout_chapter(body, "host.xhtml", 240, 100, host, {});
        assert(res.scene.warnings.empty() && res.scene.height > 200 && res.scene.links.size() == 1);
        float right = 0;
        for (const auto& c : res.scene.commands) if (c.kind == CommandKind::Text) {
            assert(!c.shaped_text && c.font && c.text_baseline > c.box.y);
            if (c.box.y < 20 && c.text == "word") right = std::max(right, c.box.x + c.box.width);
        }
        assert(std::abs(right - 240) < .01f);
        assert(SceneTextIndex(res.scene).find_text("他说：「好。」然后").size() == 1);
        // The same engine with faces keeps vertical text; without, it says so.
        bool refused = false;
        try { (void)layout_chapter("<body style='writing-mode:vertical-rl'>縦</body>", "v", 240, 240, host, {}); }
        catch (const UnsupportedLayout&) { refused = true; }
        assert(refused);
    }

    // The first screens are published once, before the rest of the chapter.
    {
        TestPlatform host;
        bookcore::reader::Options options;
        std::string body;
        for (int i = 0; i < 300; ++i) body += "<p>Paragraph " + std::to_string(i) + "</p>";
        float first = 0;
        int previews = 0;
        options.bottom = 480;
        options.preview = [&](const Scene& scene) { ++previews; first = scene.height; };
        const auto page = bookcore::reader::layout(body, "p.xhtml", 300, 480, host, options);
        assert(previews == 1 && first == 480 && page.scene.height > 4 * first);
        // Scrolling uses one surface without page gaps.
        options.continuous = true;
        const auto surface = bookcore::reader::layout(body, "p.xhtml", 300, 480, host, options);
        assert(previews == 2 && surface.scene.column_fragments.empty());
        // Hosts turn it by the screen, from paragraph to paragraph.
        assert(surface.scene.fragmentation_breaks.size() == 301);
    }

    // A picture that is missing, or has no size, never costs the chapter.
    for (const bool scroll : {false, true}) {
        struct Host : TestPlatform {
            Box image_size(const std::string& path) override {
                if (path == "ok") return {0, 0, 50, 40};
                return path == "nan" ? Box{0, 0, NAN, 40} : Box{};
            }
        } host;
        bookcore::reader::Options options;
        options.continuous = scroll;
        std::string body = "<style>figure{margin:0}</style><p>Begin</p>";
        for (const std::string image : {"<img src='gone' id='i'/>", "<img src='nan'/>", "<img src='ok' width='0' height='0'/>",
                                        "<img src='ok' style='width:0'/>", "<img src='ok' style='max-width:0'/>",
                                        "<img src='gone' width='80'/>"})
            body += image + "<p>In " + image + " line</p><div style='float:left'>" + image + "</div><div style='float:left'><p>Side</p>" +
                    image + "</div><table><tr><td>Cell" + image + "</td><td>" + image + "</td></tr></table><figure>" + image +
                    "<figcaption>Caption</figcaption></figure>";
        body += "<img src='ok'/><p>End</p>";
        const auto page = bookcore::reader::layout(body, "m.xhtml", 300, 480, host, options);
        std::string text;
        std::size_t pictures = 0;
        for (const auto& c : page.scene.commands) {
            if (c.kind == CommandKind::Text) text += c.text;
            pictures += c.kind == CommandKind::Image;
        }
        const auto times = [&](std::string_view word) {
            std::size_t count = 0;
            for (auto at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) ++count;
            return count;
        };
        assert(pictures == 1 && times("Begin") == 1 && times("End") == 1);
        assert(times("Caption") == 6 && times("Side") == 6 && times("Cell") == 6);
        const auto gone = [](const std::string& w) { return w == "Missing image: gone"; };
        assert(std::ranges::count_if(page.scene.warnings, gone) == 1);
        assert(std::ranges::none_of(page.scene.warnings, [](const auto& w) { return w.find("plain content") != std::string::npos; }));
    }

    // Pictures inside a float keep their size on a scrolling surface, and a
    // screen is turned between them, never through one.
    {
        TestPlatform host;
        bookcore::reader::Options options;
        options.continuous = true;
        const auto page = bookcore::reader::layout(
            "<style>body,div,p,figure{margin:0}div{float:left;width:140px}svg{display:block}</style>"
            "<div><p>Notes</p><figure><svg xmlns='http://www.w3.org/2000/svg' width='100' height='400'><rect width='9' height='9'/></svg>"
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='150'><rect width='9' height='9'/></svg><figcaption>End</figcaption></figure></div>"
            "<p>Along the coast</p>", "f.xhtml", 300, 480, host, options);
        std::vector<Box> pictures;
        for (const auto& c : page.scene.commands)
            if (c.kind == CommandKind::Svg) pictures.push_back(c.box);
        assert(pictures.size() == 2 && pictures[0].height == 400 && pictures[1].height == 150);
        // The caption sits below both pictures.
        const auto caption = std::ranges::find(page.scene.commands, std::string("End"), &Command::text);
        assert(caption != page.scene.commands.end() && caption->box.y >= pictures[1].y + 150);
        const auto& stops = page.scene.fragmentation_breaks;
        for (const auto& stop : stops)
            for (const auto& box : pictures)
                assert(stop.y <= box.y + .5f || stop.y >= box.y + box.height - .5f);
        PaginationConfig screen;
        screen.viewport_height = 480;
        const auto next = ContinuousPageStepIndex(page.scene).step(0, PageStepDirection::Forward, screen);
        assert(std::abs(next - pictures[1].y) < 1);
    }

    // A floated ::first-letter (a drop cap), with faces and without.
    for (const bool faces : {true, false}) {
        TestPlatform host;
        const auto res = layout_chapter(
            "<style>body,p{margin:0;font:16px/20px serif}p::first-letter{float:left;font-size:60px;line-height:1}"
            "</style><body><p>Once upon a time there was a quiet village by the sea where the boats came in at "
            "noon with nets full of fish and the gulls followed them home.</p></body>",
            "drop.xhtml", 240, 300, host, faces ? resolve : FontResolver{});
        const Command* letter = nullptr;
        const Command* rest = nullptr;
        for (const auto& c : res.scene.commands) {
            if (c.kind != CommandKind::Text) continue;
            if (!letter && c.text == "O") letter = &c;
            if (!rest && c.text.rfind("nce", 0) == 0) rest = &c;
        }
        assert(letter && rest && res.scene.warnings.empty());
        assert(letter->box.y >= -0.5f && letter->box.height > 30);
        assert(rest->box.x >= letter->box.x + letter->box.width - 0.5f);
        assert(rest->box.y < letter->box.y + letter->box.height);
    }

    // Host cancellation propagates.
    {
        TestPlatform host;
        host.cancelled = true;
        bool cancelled = false;
        try {
            (void)layout_chapter("<body><p>Text</p></body>", "cancel.xhtml", 240, 240, host, resolve);
        } catch (const Cancelled&) {
            cancelled = true;
        }
        assert(cancelled);
    }

    // Bad options and resource limits propagate; they are not content.
    {
        TestPlatform host;
        LayoutOptions bad;
        bad.page.columns = ColumnOptions{};
        bad.page.columns->count = 65;
        bool rejected = false;
        try { (void)layout_chapter("<p>A</p>", "a", 200, 300, host, resolve, bad); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
        const FontResolver limited = [](std::uint32_t) -> FontCascade { throw std::length_error("font budget"); };
        bool limited_out = false;
        try { (void)layout_chapter("<p>A</p>", "a", 200, 300, host, limited); }
        catch (const std::length_error& e) { limited_out = std::string(e.what()) == "font budget"; }
        assert(limited_out);
        // Insets wider than the page leave the paragraph readable.
        for (const auto* tight : {"<p style='padding:0 200px'>A</p>",
                                  "<body style='writing-mode:vertical-rl'><p style='padding:400px 0'>A</p></body>"}) {
            const auto res = layout_chapter(tight, "tight", 200, 300, host, resolve);
            assert(SceneTextIndex(res.scene).find_text("A").size() == 1 && !res.scene.warnings.empty());
        }
    }

    // Every entry point gives one chapter one layout, and vertical text
    // stays vertical whatever stands next to it.
    {
        namespace api = bookcore::reader;
        api::Options options;
        options.fonts = [&](uint32_t id, const Scene&) { return resolve(id); };
        struct Case { const char* markup; WritingMode mode; };
        const Case cases[] = {
            {"<body><p>Text A</p></body>", WritingMode::HorizontalTb},
            {"<style>html{writing-mode:vertical-rl}</style><body><p>A縦組</p></body>", WritingMode::VerticalRl},
            {"<style>body{writing-mode:vertical-rl}</style><body><p style='position:absolute'>A</p><p>B</p></body>",
             WritingMode::VerticalRl},
            {"<div style='position:absolute'><div><p style='position:absolute'>A</p></div></div>"
             "<p style='writing-mode:vertical-lr'>B</p>", WritingMode::HorizontalTb},
            {"<div style='display:none'><p style='writing-mode:vertical-rl'>B</p></div>"
             "<div style='position:absolute'><div><p style='position:absolute'>A</p></div></div>",
             WritingMode::HorizontalTb},
        };
        for (const auto& c : cases) {
            TestPlatform host, other;
            const auto page = api::layout(c.markup, "m1.xhtml", 240, 320, host, options);
            const auto res = layout_chapter(c.markup, "m1.xhtml", 240, 320, other, resolve);
            assert(res.diagnostics.writing_mode == c.mode);
            assert(page.scene.commands.size() == res.scene.commands.size() && page.diagnostics.items == res.diagnostics.items);
            assert(SceneTextIndex(res.scene).find_text("A").size() == 1);
        }
    }

    // M1 font states on one vertical chapter: pending, loaded, confirmed
    // missing. Pending is provisional (no preview, needs_fonts); loaded and
    // missing are confirmed; all three keep vertical writing.
    {
        namespace api = bookcore::reader;
        const std::string vertical =
            "<style>html{writing-mode:vertical-rl}</style><body><p>縦組の本文</p></body>";
        const UnicodeRange han{0x4E00, 0x9FFF};
        struct Step { const char* name; bool faces; bool pending; bool missing; };
        const Step steps[] = {
            {"pending, nothing yet", false, true, false},
            {"pending, partial faces", true, true, false},
            {"loaded", true, false, false},
            {"confirmed missing", true, false, true},
        };
        for (const auto& step : steps) {
            TestPlatform host;
            api::Options options;
            options.font_supply = [&](uint32_t id, const Scene&) {
                FontSupply supply;
                if (step.faces) supply.fonts = resolve(id);
                if (step.pending) supply.pending = {han};
                if (step.missing) supply.missing = {han};
                return supply;
            };
            bool previewed = false;
            options.preview = [&](const Scene&) { previewed = true; };
            options.top = 0; options.bottom = 480;
            const auto page = api::layout(vertical, "fonts.xhtml", 300, 480, host, options);
            const auto& d = page.diagnostics;
            const bool provisional = step.pending;
            assert(d.needs_fonts == provisional);
            assert(d.font_error.empty());
            const auto has = [&](DiagnosticCode code) {
                return std::ranges::any_of(d.items, [&](const auto& item) { return item.code == code; });
            };
            assert(has(DiagnosticCode::FontsPending) == provisional);
            if (provisional) {
                assert(d.pending_fonts == std::vector<UnicodeRange>{han});
                assert(!previewed);
                const auto& item = *std::ranges::find_if(d.items, [](const auto& i) {
                    return i.code == DiagnosticCode::FontsPending; });
                assert(item.handling == DiagnosticHandling::Provisional && item.subject == "U+4E00-9FFF");
            }
            const bool upright = std::ranges::any_of(page.scene.commands, [](const auto& c) {
                return c.text_axis == TextAxis::VerticalUpright; });
            assert(upright == step.faces);  // vertical in every state that can draw it
            if (step.missing) {
                assert(d.missing_fonts == std::vector<UnicodeRange>{han} && has(DiagnosticCode::FontsMissing));
                const auto& item = *std::ranges::find_if(d.items, [](const auto& i) {
                    return i.code == DiagnosticCode::FontsMissing; });
                assert(item.handling == DiagnosticHandling::Substituted && item.subject == "U+4E00-9FFF");
            }
        }
        // Invalid supplies are caller errors.
        TestPlatform host;
        api::Options options;
        options.font_supply = [&](uint32_t id, const Scene&) {
            FontSupply supply;
            supply.fonts = resolve(id);
            supply.pending = {{0x9FFF, 0x4E00}};
            return supply;
        };
        bool rejected = false;
        try { (void)api::layout(vertical, "fonts.xhtml", 300, 480, host, options); }
        catch (const std::invalid_argument& error) {
            rejected = dynamic_cast<const UnsupportedLayout*>(&error) == nullptr;
        }
        assert(rejected);
    }

    // A chapter with a formula and content shown plainly keeps the formula.
    {
        namespace api = bookcore::reader;
        api::Options options;
        options.fonts = [&](uint32_t id, const Scene&) { return resolve(id); };
        TestPlatform host;
        const auto page = api::layout("<body><p>Try <button>A</button></p><p><math><mi>x</mi></math></p></body>",
                                      "math.xhtml", 240, 320, host, options);
        assert(page.diagnostics.requested.math && !page.diagnostics.needs_fonts);
        assert(SceneTextIndex(page.scene).find_text("A").size() == 1);
        // Without faces the provisional page shows the formula's text.
        options.fonts = {};
        const auto waiting = api::layout("<body><p><math><mi>x</mi><mo>+</mo><mn>1</mn></math></p></body>",
                                         "math.xhtml", 240, 320, host, options);
        assert(waiting.diagnostics.needs_fonts && SceneTextIndex(waiting.scene).find_text("x+1").size() == 1);
    }

    return 0;
}
