#if defined(NDEBUG)
#error "Flow tests require assertions"
#endif
#include "book/core/html_flow.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"
#include "../src/html_checkpoint.h"
#include "../src/html_flow_orthogonal.h"

#include <cassert>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace bookcore::html;
struct Cancel {};
struct Host final : Platform {
    std::uint32_t id = 0;
    mutable int remaining = -1;
    void check_cancelled() const override {
        if (remaining == 0) throw Cancel{};
        if (remaining > 0) --remaining;
    }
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
}

int main(int argc, char** argv) {
    assert(argc == 2 || argc == 3);
    std::ifstream file(argv[1], std::ios::binary);
    assert(file);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    auto face = engine.load_font(bytes);
    FlowFontResolver resolve = [&](std::uint32_t) {
        return FlowFonts{{face}, {GlyphFont{"FieldJP"}}};
    };
    if (argc == 3) {
        // Optional independent-process memory probe. Use the same chapter,
        // host and forward traversal, varying only paint retention.
        const std::string mode = argv[2];
        assert(mode == "stream" || mode == "prefix");
        std::string chapter = "<style>body,p{margin:0;font:18px/24px serif}</style><body>";
        for (int i = 0; i < 1600; ++i) {
            chapter += "<p>";
            for (int j = 0; j < 10; ++j) chapter += "海辺の駅から。";
            chapter += "</p>";
        }
        Host h;
        FlowCursor layout(chapter + "</body>", "long", 390, 844, h, resolve);
        std::size_t total = 0, peak = 0, count = 0;
        std::uint64_t digest = 0;
        auto inspect = [&](const auto& commands, std::size_t first) {
            ++count;
            peak = std::max(peak, commands.size());
            for (auto i = first; i < commands.size(); ++i) {
                const auto& c = commands[i];
                digest = (digest * 31 + c.text_node) * 31 + c.source_begin;
                ++total;
            }
        };
        if (mode == "stream") {
            FlowPageStream stream(std::move(layout));
            while (stream.next()) inspect(stream.page().commands, 0);
        } else {
            while (layout.next()) inspect(layout.scene().commands, total);
        }
        std::cout << count << " " << total << " " << peak << " " << digest << "\n";
        return 0;
    }
    const std::string style = "<style>html{writing-mode:vertical-rl}body{font:20px/1.6 serif}"
                              "p{margin:0}</style>";
    std::string source = style + "<body id='book'><p id='title'>海辺の駅</p><p id='chapter'>";
    for (int i = 0; i < 80; ++i) source += "海辺の駅から。";
    source += "</p><p>駅</p></body>";
    Host basic;
    FlowCursor complete(source, "ja", 200, 260, basic, resolve);
    assert(complete.writing_mode() == bookcore::WritingMode::VerticalRl);
    const auto full = complete.finish();
    assert(complete.done() && !complete.next());
    const auto reference = serialize_scene(full);

    {
        Host rolling;
        FlowPageStream stream(FlowCursor(source, "ja", 200, 260, rolling, resolve));
        throws<std::logic_error>([&] { (void)stream.page(); });
        std::size_t seen = 0;
        while (stream.next()) {
            const auto& page = stream.page();
            assert(page.height == 260 && page.fragmentation_breaks.size() == 2);
            const auto n = stream.pages_emitted() - 1;
            for (const auto& fragment : page.flow_fragments) assert(!fragment.page);
            for (const auto& c : page.commands) {
                const auto& original = full.commands.at(seen++);
                assert(c.text == original.text && c.source_begin == original.source_begin &&
                       c.text_node == original.text_node && c.source_end == original.source_end);
                assert(c.box.x == original.box.x && c.box.y + n * 260 == original.box.y);
            }
            const auto saved = serialize_scene(page);
            assert(serialize_scene(deserialize_scene(saved)) == saved);
            if (!stream.done()) {
                rolling.remaining = 1;
                throws<Cancel>([&] { stream.next(); });
                assert(stream.pages_emitted() == n + 1 && serialize_scene(stream.page()) == saved);
                rolling.remaining = -1;
            }
        }
        assert(seen == full.commands.size() && stream.pages_emitted() == complete.pages_emitted());
        assert(stream.done() && !stream.next());
    }

    // Different byte origins, collapsed spaces, multiple nodes and two
    // styles must produce the same commands and selection data after reuse.
    for (const auto& text : {source, std::string("<p>海辺   海辺 海辺</p><p>駅 海辺  "
             "<span style='color:red;font-size:23px'>海辺</span> 海辺</p>")}) {
        std::vector<std::uint8_t> expected;
        for (auto budget : {0u, 512u, 1048576u}) {
            FlowOptions config;
            config.shape_cache_bytes = budget;
            Host h;
            FlowCursor test(text, "ja", 200, 260, h, resolve, config);
            throws<std::logic_error>([&] { (void)std::move(test).take_prefix(); });
            const auto bytes = serialize_scene(test.finish());
            if (!budget) expected = bytes;
            else assert(expected == bytes);
        }
    }

    for (auto stage : {LayoutStage::HtmlParsed, LayoutStage::PreviewLayoutFrontier,
                       LayoutStage::LayoutComplete, LayoutStage::FullPaintComplete}) {
        Host probe;
        FlowOptions settings;
        bool once = true;
        settings.stage_ready = [&](LayoutStage now) {
            if (now != stage || !once) return;
            if (stage == LayoutStage::HtmlParsed) throw Cancel{};
            once = false;
            probe.remaining = 0;
        };
        if (stage == LayoutStage::HtmlParsed) {
            throws<Cancel>([&] { FlowCursor aborted(source, "ja", 200, 260, probe, resolve, settings); });
            throws<Cancel>([&] { layout_staged(source, "ja", 200, 260, probe, 0, 260,
                [](const Scene&) {}, {}, {}, settings.stage_ready); });
            continue;
        }
        FlowCursor retry(source, "ja", 200, 260, probe, resolve, settings);
        while (retry.pages_emitted() + 1 < complete.pages_emitted() &&
               stage != LayoutStage::PreviewLayoutFrontier) assert(retry.next());
        const auto count = retry.pages_emitted();
        const auto before = count ? retry.checkpoint("v1") : std::vector<std::uint8_t>{};
        throws<Cancel>([&] { retry.next(); });
        probe.remaining = -1;
        assert(!once && !retry.done() && retry.pages_emitted() == count);
        if (count) assert(retry.checkpoint("v1") == before);
        else assert(retry.scene().commands.empty());
        assert(serialize_scene(retry.finish()) == reference);
    }

    // Cancel during a long paragraph, and again while a page is being
    // published. Neither attempt may leave a partial prefix or a stale id.
    Host host;
    bool fail_stage = false;
    FlowOptions options;
    bool styles_ready = false;
    options.stage_ready = [&](LayoutStage stage) {
        assert(stage != LayoutStage::RenderTreeCreated && stage != LayoutStage::FirstLettersPrepared);
        if (stage == LayoutStage::StylesComputed) styles_ready = true;
        if (stage == LayoutStage::DocumentCreated) assert(styles_ready);
        if (fail_stage && stage == LayoutStage::PreviewLayoutFrontier) throw Cancel{};
    };
    FlowCursor cursor(source, "ja", 200, 260, host, resolve, options);
    assert(styles_ready);
    host.remaining = 8;
    throws<Cancel>([&] { cursor.next(); });
    assert(cursor.scene().commands.empty() && cursor.scene().anchors.empty() && !cursor.done());
    host.remaining = -1;
    fail_stage = true;
    throws<Cancel>([&] { cursor.next(); });
    assert(cursor.scene().commands.empty() && cursor.scene().fragmentation_breaks.empty());
    fail_stage = false;
    assert(cursor.next());
    const auto prefix = cursor.checkpoint("font-v1");
    host.remaining = 0;
    throws<Cancel>([&] { cursor.next(); });
    assert(cursor.pages_emitted() == 1 && cursor.checkpoint("font-v1") == prefix);
    host.remaining = -1;
    assert(serialize_scene(cursor.finish()) == reference);

    Host fresh;
    FlowCursor resumed(source, "ja", 200, 260, fresh, resolve);
    throws<std::invalid_argument>([&] { resumed.restore(prefix, "font-v2"); });
    auto broken = prefix;
    broken[broken.size() / 2] ^= 1;
    throws<std::invalid_argument>([&] { resumed.restore(broken, "font-v1"); });
    // Rewrite the continuation offset with an otherwise valid checksum.
    broken = prefix;
    ++broken[20];
    broken.resize(broken.size() - 8);
    detail::CheckpointWriter inconsistent{broken};
    inconsistent.wide(detail::checksum(broken));
    throws<std::invalid_argument>([&] { resumed.restore(inconsistent.data, "font-v1"); });
    fresh.remaining = 0;
    throws<Cancel>([&] { resumed.restore(prefix, "font-v1"); });
    assert(resumed.scene().commands.empty() && !resumed.pages_emitted());
    fresh.remaining = -1;
    resumed.restore(prefix, "font-v1");
    assert(resumed.pages_emitted() == 1);
    assert(serialize_scene(resumed.finish()) == reference);
    Host changed;
    FlowCursor other(source + " ", "ja", 200, 260, changed, resolve);
    throws<std::invalid_argument>([&] { other.restore(prefix, "font-v1"); });
    Host alternate;
    FlowOptions optimized;
    optimized.paragraph = ParagraphStrategy::Optimized;
    FlowCursor other_strategy(source, "ja", 200, 260, alternate, resolve, optimized);
    throws<std::invalid_argument>([&] { other_strategy.restore(prefix, "font-v1"); });
    Host remapped;
    remapped.id = 500;
    FlowCursor moved(source, "ja", 200, 260, remapped, resolve);
    moved.restore(prefix, "font-v1");
    const auto final = moved.finish();
    assert(final.commands.size() == full.commands.size());
    for (std::size_t i = 0; i < full.commands.size(); ++i) {
        assert(final.commands[i].font == full.commands[i].font + 500);
        assert(final.commands[i].text == full.commands[i].text);
        assert(final.commands[i].box == full.commands[i].box);
    }
    throws<std::invalid_argument>([&] {
        // Unavailable intrinsic size is reported on demand, not at DOM read.
        FlowCursor missing(style + "<body><p>海<img src='x'/>辺</p></body>", "ja",
                           200, 260, changed, resolve);
        (void)missing.finish();
    });
    {
        FlowCursor illustrated(style + "<body><p>海<img src='x' style='width:32px;height:24px'/>辺</p></body>",
                               "ja", 200, 260, changed, resolve);
        const auto scene = illustrated.finish();
        const auto image = std::find_if(scene.commands.begin(), scene.commands.end(),
            [](const auto& c) { return c.kind == CommandKind::Image; });
        assert(image != scene.commands.end() && image->box.width == 32 && image->box.height == 24);
    }
    // Vertical bidirectional runs (dir='rtl' and inline RTL script) are supported sideways.
    for (const auto& input : {"<p dir='rtl'>AB</p>", "<p>AB אב</p>"}) {
        Host vh;
        FlowCursor vbidi(style + "<body>" + input + "</body>", "ja", 200, 260, vh, resolve);
        const auto sc = vbidi.finish();
        assert(!sc.commands.empty());
        assert(std::ranges::any_of(sc.commands, [](const Command& c) {
            return c.kind == CommandKind::Text && c.text_axis == TextAxis::VerticalSideways;
        }));
    }
    for (const auto& input : {"<p style='position:absolute'>A B</p>",
                              "<p style='position:fixed'>A B</p>"}) {
        throws<std::invalid_argument>([&] {
            FlowCursor unsupported(style + "<body>" + input + "</body>", "ja", 200, 260, changed, resolve);
            (void)unsupported.finish();
        });
    }
    for (std::string pseudo : {"first-letter", "first-line"}) {
        throws<std::invalid_argument>([&] {
            FlowCursor unsupported("<style>p::" + pseudo + "{color:red}</style><p>ABC</p>",
                                   "en", 200, 260, changed, resolve);
            (void)unsupported.finish();
        });
    }
    FlowCursor spaced("<body><p>  A \n  B  <br/>C </p></body>", "en", 200, 260, changed, resolve);
    const auto normal = spaced.finish();
    assert(normal.commands.size() == 4);
    const auto& space = normal.commands[1];
    assert(space.text == " \n  " && space.source_end == space.source_begin + 4);
    const auto& g = space.shaped_text->runs.front().glyphs;
    assert(g.size() == 1 && g.front().source_end == space.source_end);
    assert(normal.commands[2].box.y < normal.commands[3].box.y);

    // Four 20px lines fit. A fifth line must not be stranded by itself.
    const auto pages = [&](std::string html, std::string rule, int height = 80) {
        Host test;
        const std::string src = "<style>body,p{margin:0;font:16px/20px serif}" + rule +
                                "</style><body>" + html + "</body>";
        FlowCursor flow(src, "test", 200, height, test, resolve);
        std::vector<std::string> result;
        std::size_t count = 0;
        while (flow.next()) {
            std::string letters;
            for (; count < flow.scene().commands.size(); ++count)
                letters += flow.scene().commands[count].text;
            result.push_back(letters);
            if (!flow.done()) {
                const auto bytes = flow.checkpoint("same-font");
                FlowCursor restarted(src, "test", 200, height, test, resolve);
                restarted.restore(bytes, "same-font");
                flow = std::move(restarted);
            }
        }
        return result;
    };
    using Pages = std::vector<std::string>;
    const auto five = "<p>A<br/>B<br/>C<br/>D<br/>E</p>";
    assert(pages(five, "p{widows:2;orphans:2}") == Pages({"ABC","DE"}));
    assert(pages(five, "p{widows:3;orphans:2}") == Pages({"AB","CDE"}));
    assert(pages(five, "p{widows:1;orphans:1}") == Pages({"ABCD","E"}));
    assert(pages(five, "p{widows:3;orphans:3}", 20) == Pages({"A","B","C","D","E"}));
    assert(pages("<p>A<br/>B<br/>C</p><p>D<br/>E<br/>F</p>", "p{orphans:2}") ==
           Pages({"ABC","DEF"}));
    assert(pages("<p>A<br/>B</p><p>C<br/>D<br/>E</p>", "p{break-inside:avoid}") ==
           Pages({"AB","CDE"}));
    assert(pages("<p>A</p><p>B</p>", "p{break-before:page}") == Pages({"A","B"}));
    assert(pages("<p>A</p><p>B</p>", "p{break-after:page}") == Pages({"A","B"}));

    // A hidden run still occupies its original slot, including a vertical
    // combined cell. Only the explicitly visible child reopens the link.
    for (const std::string direction : {"horizontal-tb", "vertical-rl"}) {
        const auto source = "<style>html{writing-mode:" + direction +
            "}body,p{margin:0;font:16px/24px serif}.show{visibility:visible}</style>"
            "<body><p>A<span role='doc-pagebreak' id='leaf'></span>"
            "<a href='#secret' id='concealed' class='mask'>B</a>"
            "<a href='#public' class='mask'>C<span class='show'>D</span>E</a>"
            "<span class='mask' style='text-combine-upright:all'>12</span>F</p>"
            "<p id='hidden' class='mask' style='border-top:2px solid red'>G</p>"
            "<p id='public'>H</p></body>";
        Host before, after;
        const auto control = FlowCursor(source, "test", 240, 240, before, resolve).finish();
        const auto scene = deserialize_scene(serialize_scene(FlowCursor(
            source, "test", 240, 240, after, resolve, {}, ".mask{visibility:hidden}").finish()));
        const SceneTextIndex text(scene);
        const SceneInteractionIndex links(scene);
        assert(control.text_nodes.size() == scene.text_nodes.size());
        for (std::size_t i = 0; i < scene.text_nodes.size(); ++i) {
            const auto& a = scene.text_nodes[i];
            const auto& b = control.text_nodes[i];
            assert(a.id == b.id && a.text == b.text && a.html_source_begin == b.html_source_begin &&
                   a.html_source_end == b.html_source_end);
        }
        assert(scene.commands.size() == 4 && scene.links.size() == 1);
        assert(!links.element_anchor("concealed") && !links.element_anchor("hidden"));
        for (const auto& c : control.commands) {
            if (c.kind != CommandKind::Text) continue;
            const auto x = c.box.x + c.box.width / 2, y = c.box.y + c.box.height / 2;
            const auto visible = c.text == "A" || c.text == "D" || c.text == "F" || c.text == "H";
            const auto painted = std::ranges::find(scene.commands, c.text_node, &Command::text_node);
            const auto geometry = text.selection_geometry({c.text_node, c.source_begin}, {c.text_node, c.source_end});
            const auto link = links.hit_test_link(x, y);
            if (!visible) {
                assert(painted == scene.commands.end() && geometry.empty() && !link);
                assert(!text.hit_test(x, y, 0) && !text.caret_geometry({c.text_node, c.source_begin}));
            } else {
                assert(painted != scene.commands.end() && painted->box == c.box && !geometry.empty());
                if (c.text == "D") {
                    assert(link && link->href == "#public");
                    const auto leaf = links.element_anchor("leaf");
                    assert(leaf && leaf->bounds == c.box);
                } else assert(!link);
            }
        }
    }

    // Every nonfinal page is resumed by pages(), even a completely blank
    // one. The last painted range may be several lines behind the cursor.
    const auto hidden = ".mask{visibility:hidden}p{orphans:1;widows:1}";
    assert(pages("<p>A <span class='mask'>B<br/>C<br/>D</span><br/>E</p>", hidden, 20) ==
           Pages({"A ", "", "", "E"}));
    assert(pages("<p class='mask'>A<br/>B</p><p>C</p>", hidden, 20) == Pages({"", "", "C"}));
    assert(pages("<p><ruby>A<rt class='mask'>B</rt></ruby></p>"
                 "<p style='break-before:page'>C</p>", hidden) == Pages({"A", "C"}));
    // Restoring floating text, table cells and promoted notes validates
    // their coverage separately. Each has a non-painted source suffix.
    assert(pages("<p style='float:left;width:40px'>A<span class='mask'>X</span></p><p>B</p>"
                 "<table style='break-before:page'><tr><td>C<span class='mask'>Y</span></td></tr></table>"
                 "<p style='break-before:page'>D<a role='doc-noteref' href='#n'>1</a></p>"
                 "<aside id='n' role='doc-footnote'>F<span class='mask'>Z</span></aside>"
                 "<p style='break-before:page'>E</p>", hidden, 120) == Pages({"AB", "C", "D1F", "E"}));
    throws<std::invalid_argument>([&] {
        FlowCursor unsupported("<p><img style='visibility:hidden' src='image.png'/></p>",
                               "test", 200, 260, changed, resolve);
    });

    // Page markers use the first painted source run after the boundary.
    // Do not manufacture text for an empty marker, even at a forced break.
    for (const std::string direction : {"horizontal-tb", "vertical-rl"}) {
        const auto head = "<style>html{writing-mode:" + direction +
            "}body,p{margin:0;font:16px/20px serif}</style><body>";
        const auto marked = head +
            "<p>海<span epub:type='pagebreak' id='i'></span>辺</p>"
            "<span role='doc-pagebreak' id='ii'></span>"
            "<p style='break-before:page'><span epub:type='pagebreak' id='三'></span>"
            "<span style='display:none' role='doc-pagebreak' id='hidden'></span>"
            "<em>駅</em><span role='doc-pagebreak' id='tail'></span></p></body>";
        Host original;
        FlowCursor cursor(marked, "leaves", 220, 200, original, resolve);
        assert(cursor.next() && !cursor.done());
        const SceneInteractionIndex first(cursor.scene());
        assert(first.element_anchor("i") && !first.element_anchor("ii"));
        const auto bytes = cursor.checkpoint("print");
        const auto finished = serialize_scene(cursor.finish());
        Host fresh;
        FlowCursor resumed(marked, "leaves", 220, 200, fresh, resolve);
        resumed.restore(bytes, "print");
        assert(serialize_scene(resumed.finish()) == finished);
        const auto scene = deserialize_scene(finished);
        const SceneInteractionIndex links(scene);
        assert(!links.element_anchor("hidden") && !links.element_anchor("tail"));
        assert(scene.anchors.size() == 3 && resumed.pages_emitted() == 2);
        for (const auto& a : scene.anchors) {
            const auto text = a.id == "i" ? "辺" : "駅";
            const auto it = std::ranges::find(scene.commands, text, &Command::text);
            assert(it != scene.commands.end() && it->box == a.bounds);
            assert((a.id == "i") == (a.bounds.y < 200));
        }
    }

    // Inline <svg>: figure+caption plate, floating SVG, inline SVG in horizontal & vertical modes.
    for (const std::string direction : {"horizontal-tb", "vertical-rl", "vertical-lr"}) {
        const std::string svg_doc =
            "<style>html{writing-mode:" + direction + "}body,p,figure,figcaption{margin:0;padding:0;font:16px/20px serif}"
            "figure{break-before:page;break-after:page;break-inside:avoid}svg{display:block;margin:0 auto}</style><body>"
            "<p>A<svg xmlns='http://www.w3.org/2000/svg' width='16' height='12' viewBox='0 0 16 12'>"
            "<rect width='16' height='12' fill='#123'/></svg>B</p>"
            "<figure id='fig'><svg id='art' xmlns='http://www.w3.org/2000/svg' width='100' height='120' viewBox='0 0 100 120'>"
            "<rect width='100' height='120' fill='#456'/></svg><figcaption id='cap'>Cap</figcaption></figure>"
            "<svg style='float:left' xmlns='http://www.w3.org/2000/svg' width='40' height='40' viewBox='0 0 40 40'>"
            "<circle cx='20' cy='20' r='18' fill='#789'/></svg><p>End</p></body>";
        Host h;
        FlowCursor cur(svg_doc, "svg-test", 220, 260, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("svg-v1"));
        assert(cur.pages_emitted() == 3 && cps.size() == 2);
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        assert(sc.svgs.size() == 3);
        int svg_cmds = 0;
        for (const auto& c : sc.commands) if (c.kind == CommandKind::Svg) {
            ++svg_cmds;
            assert(c.box.width > 0 && c.box.height > 0);
        }
        assert(svg_cmds == 3);
        const SceneInteractionIndex ix(sc);
        const auto art = ix.element_anchor("art");
        assert(art && std::abs(art->bounds.width - 100.f) < .01f && std::abs(art->bounds.height - 120.f) < .01f);
        for (std::size_t i = 0; i < cps.size(); ++i) {
            Host rh;
            FlowCursor resumed(svg_doc, "svg-test", 220, 260, rh, resolve);
            resumed.restore(cps[i], "svg-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
    }

    // HTML lists (<nav>, <ul>, <ol>, <li>, <dl>, <dt>, <dd>) with generated non-source markers.
    {
        const std::string list_doc =
            "<style>body,p,ul,ol,li,dl,dt,dd,nav{margin:0;font:16px/20px serif}"
            "ul,ol{padding-left:40px}ol.roman{list-style-type:lower-roman}"
            "ol.inside{list-style-position:inside;list-style-type:upper-alpha}</style><body>"
            "<nav hidden='hidden'><ol><li>SkipMe</li></ol></nav>"
            "<nav><ol start='3'><li>First<ul style='list-style-type:circle'><li>Sub</li></ul></li>"
            "<li value='7'><p>ParaOne</p><p>ParaTwo</p></li></ol></nav>"
            "<ol class='roman' reversed='reversed'><li>R1</li><li>R2</li><li>R3</li><li>R4</li></ol>"
            "<ol class='inside'><li>Alpha</li></ol>"
            "<dl><dt>Term</dt><dd>Def</dd></dl></body>";
        Host h;
        FlowCursor cur(list_doc, "list-test", 220, 80, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("list-v1"));
        assert(!cps.empty());
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        for (const auto& cp : cps) {
            Host rh;
            FlowCursor resumed(list_doc, "list-test", 220, 80, rh, resolve);
            resumed.restore(cp, "list-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
        std::vector<std::string> markers;
        std::string copied;
        SceneTextIndex tidx(sc);
        for (const auto& c : sc.commands) {
            if (c.kind != CommandKind::Text) continue;
            assert(c.text != "SkipMe");
            if (!c.text_node) {
                assert(!c.source_begin && !c.source_end);
                assert(!tidx.hit_test(c.box.x + c.box.width / 2, c.box.y + c.box.height / 2, 0));
                markers.push_back(c.text);
            } else copied += c.text;
        }
        // Expected markers: 3., circle (with font glyph fallback), 7., iv., iii., ii., i., A.
        assert(markers.size() == 8 && markers[0] == "3." &&
               (markers[1] == "\u25E6" || markers[1] == "\u25CB" || markers[1] == "o" || markers[1] == "-") &&
               markers[2] == "7." && markers[3] == "iv." && markers[4] == "iii." &&
               markers[5] == "ii." && markers[6] == "i." && markers[7] == "A.");
        assert(copied == "FirstSubParaOneParaTwoR1R2R3R4AlphaTermDef");
        assert(tidx.find_text("3.").empty() && tidx.find_text("iv.").empty());
        // Vertical list with tight gutter falls back cleanly without negative coordinates.
        Host vh;
        FlowOptions vopt;
        vopt.writing_mode = bookcore::WritingMode::VerticalRl;
        FlowCursor vcur(list_doc, "list-vrl", 180, 220, vh, resolve, vopt);
        const auto vsc = vcur.finish();
        for (const auto& c : vsc.commands) assert(c.box.x >= -0.01f && c.box.y >= -0.01f);
        // list-style-image is explicitly rejected.
        throws<std::invalid_argument>([&] {
            FlowCursor bad("<ul style='list-style-image:url(dot.png)'><li>X</li></ul>",
                           "bad-list", 200, 200, changed, resolve);
            (void)bad.finish();
        });
    }

    // Preformatted text (<pre>, <code>, white-space: pre / pre-wrap / pre-line).
    {
        const std::string pre_doc =
            "<style>body,pre,p{margin:0;padding:0;font:16px/20px serif}</style><body>"
            "<pre id='code'>  A\tB\n\nC   D\r\n" + std::string(40, 'W') + "</pre>"
            "<p style='white-space:pre-line'>  E   F\n  G  </p></body>";
        Host h;
        FlowCursor cur(pre_doc, "pre-test", 160, 60, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("pre-v1"));
        assert(cur.pages_emitted() >= 2 && !cps.empty());
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        for (const auto& cp : cps) {
            Host rh;
            FlowCursor resumed(pre_doc, "pre-test", 160, 60, rh, resolve);
            resumed.restore(cp, "pre-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
        // Check leading spaces indent 'A', tab advances more than 1 space, blank line skips 20px,
        // long 'W' run wraps within 160px, and pre-line collapses spaces while keeping newline.
        const auto find_cmd = [&](const std::string& t) -> const Command& {
            const auto it = std::ranges::find_if(sc.commands, [&](const Command& c) {
                return c.kind == CommandKind::Text && c.text == t;
            });
            assert(it != sc.commands.end());
            return *it;
        };
        const auto& a = find_cmd("A");
        const auto& b = find_cmd("B");
        const auto& c = find_cmd("C");
        const auto& e = find_cmd("E");
        const auto& g = find_cmd("G");
        assert(a.box.x > 0 && b.box.x > a.box.x + a.box.width + 8.f);
        assert(c.box.y >= a.box.y + 40.f - 0.01f); // Blank line between A B and C D.
        assert(e.box.x == 0 && g.box.x == 0 && g.box.y > e.box.y);
        for (const auto& cmd : sc.commands)
            if (cmd.kind == CommandKind::Text) assert(cmd.box.x + cmd.box.width <= 160.01f);
        SceneTextIndex tidx(sc);
        const auto hits = tidx.find_text("C   D");
        assert(hits.size() == 1);
    }

    // An opposite-progression island keeps its parent's inline axis.
    // Check both physical directions, including placement after a page break.
    for (const bool rl : {false, true}) {
        const std::string mixed = std::string("<style>html{writing-mode:") +
            (rl ? "vertical-rl" : "vertical-lr") +
            "}body,p,div{margin:0;padding:0;font:16px/22px serif}"
            "#island{height:100px;padding:3px;writing-mode:" + (rl ? "vertical-lr" : "vertical-rl") +
            "}#after{break-before:page}</style><body><p id='before'>朝</p>"
            "<div id='island'><p id='one'><a href='#after'>海辺</a></p>"
            "<p id='two'>駅</p></div><p id='after'>春</p></body>";
        for (bool scroll : {false, true}) {
            Host host;
            FlowOptions opts;
            opts.continuous = scroll;
            FlowCursor cur(mixed, "mixed", 180, 230, host, resolve, opts);
            assert(cur.next());
            std::vector<std::uint8_t> checkpoint;
            if (!scroll) {
                assert(!cur.done());
                checkpoint = cur.checkpoint("mixed-1");
            }
            const auto scene = cur.finish();
            SceneInteractionIndex index(scene);
            const auto island = index.element_anchor("island");
            const auto before = index.element_anchor("before");
            const auto one = index.element_anchor("one");
            const auto two = index.element_anchor("two");
            assert(island && before && one && two);
            assert(rl ? before->bounds.x > island->bounds.x : before->bounds.x < island->bounds.x);
            assert(rl ? one->bounds.x < two->bounds.x : one->bounds.x > two->bounds.x);
            for (const auto& rect : {one->bounds, two->bounds}) {
                assert(rect.x >= island->bounds.x && rect.y >= island->bounds.y);
                assert(rect.x + rect.width <= island->bounds.x + island->bounds.width + 0.01f);
                assert(rect.y + rect.height <= island->bounds.y + island->bounds.height + 0.01f);
            }
            assert(scene.links.size() == 1 && scene.links.front().href == "#after");
            assert(SceneTextIndex(scene).count_text("海辺") == 1);
            if (!scroll) {
                Host cold;
                FlowCursor resumed(mixed, "mixed", 180, 230, cold, resolve, opts);
                resumed.restore(checkpoint, "mixed-1");
                assert(serialize_scene(resumed.finish()) == serialize_scene(scene));
            }
        }
    }

    // Four lines fit. Five lines with widows:2 must split 3+2.
    {
        flow::Block block;
        block.writing_mode = bookcore::WritingMode::VerticalRl;
        block.child_blocks.resize(2);
        auto& head = block.child_blocks.front();
        auto& tail = block.child_blocks.back();
        const auto sizes = [&](int first_count, int second_count, float capacity) {
            const auto plan = flow::plan_orthogonal(block, true, capacity, 100,
                [&](const flow::Block& child, float) {
                    flow::OrthogonalPreparedBlock result;
                    result.lines.resize(&child == &head ? first_count : second_count, {10, {}});
                    return result;
                });
            std::vector<std::size_t> counts;
            for (const auto& strip : plan.strips) {
                counts.push_back(strip.line_end - strip.line_begin);
                assert(strip.parent_extent == counts.back() * 10);
            }
            return counts;
        };
        assert((sizes(5, 0, 40) == std::vector<std::size_t>{3, 2}));
        assert((sizes(3, 3, 40) == std::vector<std::size_t>{3, 3}));
        assert((sizes(1, 5, 40) == std::vector<std::size_t>{4, 2}));
        tail.avoid_inside = true;
        assert((sizes(2, 4, 40) == std::vector<std::size_t>{2, 4}));
        assert((sizes(0, 5, 40) == std::vector<std::size_t>{3, 2}));
        assert((sizes(0, 3, 10) == std::vector<std::size_t>{1, 1, 1}));
    }

    // An auto-sized container with only child paragraphs is not an empty
    // bookmark. Preserve its contents and feed forced breaks to the pager.
    for (const std::string parent : {"horizontal-tb", "vertical-rl", "vertical-lr"}) {
        const std::string child = parent == "vertical-rl" ? "horizontal-tb" : "vertical-rl";
        const std::string head = "<style>html{writing-mode:" + parent +
            "}body,p,div{margin:0;padding:0;font:16px/22px serif}#book{writing-mode:" + child +
            "}#one{text-align:center}#two{text-align:right}#three{text-indent:8px}";
        const std::string body =
            "</style><body><p>Before</p><div id='book'><p id='one'>春の朝</p>"
            "<p id='two'><a href='#one'>海辺</a></p><p id='three'>駅</p></div><p>After</p></body>";
        const auto doc = head + "#one{break-after:left}#two{break-before:right;break-after:page}" + body;
        for (bool scroll : {false, true}) {
            Host host;
            FlowOptions opts;
            opts.continuous = scroll;
            FlowCursor cur(doc, "auto-sized", 300, 400, host, resolve, opts);
            std::vector<std::vector<std::uint8_t>> cps;
            while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("mixed-breaks"));
            assert(cur.pages_emitted() == (scroll ? 1 : 3));
            const auto& scene = cur.scene();
            const SceneInteractionIndex links(scene);
            const SceneTextIndex index(scene);
            assert(index.count_text("春の朝") == 1 && index.count_text("海辺") == 1);
            assert(index.count_text("駅") == 1 && scene.links.size() == 1);
            assert(scene.links.front().href == "#one");
            assert(links.element_anchor("book") && links.element_anchor("one") &&
                   links.element_anchor("two") && links.element_anchor("three"));
            const auto second = links.element_anchor("two")->bounds;
            const auto hit = scene.links.front().bounds;
            assert(second.width > 0 && second.height > 0);
            assert(hit.x >= second.x - 0.01f && hit.y >= second.y - 0.01f);
            assert(hit.x + hit.width <= second.x + second.width + 0.01f);
            assert(hit.y + hit.height <= second.y + second.height + 0.01f);
            bool checked_center = false;
            for (const auto& cmd : scene.commands) {
                if (cmd.kind != CommandKind::Text || cmd.text.find("春") == std::string::npos) continue;
                checked_center = true;
                const auto first = links.element_anchor("one")->bounds;
                assert(cmd.box.x >= first.x - 0.01f && cmd.box.y >= first.y - 0.01f);
                assert(cmd.box.x + cmd.box.width <= first.x + first.width + 0.01f);
                assert(cmd.box.y + cmd.box.height <= first.y + first.height + 0.01f);
            }
            assert(checked_center);
            const auto quote = index.capture_selector(index.find_text("海辺").front());
            assert(quote && quote->exact == "海辺");
            if (!scroll) {
                assert(scene.fragmentation_breaks.at(1).page_side == FragmentationPageSide::Right);
                assert(second.y >= 400 && second.y < 800);
                assert(links.element_anchor("three")->bounds.y >= 800);
            }
            for (const auto& cp : cps) {
                Host cold;
                FlowCursor resumed(doc, "auto-sized", 300, 400, cold, resolve, opts);
                resumed.restore(cp, "mixed-breaks");
                const auto& restored = resumed.finish();
                assert(resolve_text_quote(restored, *quote));
                assert(serialize_scene(restored) == serialize_scene(scene));
            }
        }

        Host host;
        FlowOptions opts;
        opts.columns = FlowColumns{.count = 2, .gap = 12, .fill = ColumnFill::Auto};
        FlowCursor columns(head + "#two{break-before:column}" + body,
                           "mixed-columns", 360, 480, host, resolve, opts);
        const auto result = columns.finish();
        const SceneInteractionIndex ids(result);
        assert(columns.pages_emitted() == 1);
        const auto one = ids.element_anchor("one"), two = ids.element_anchor("two");
        assert(one && two);
        if (parent == "horizontal-tb") assert(one->bounds.x < 180 && two->bounds.x > 180);
        else assert(one->bounds.y < 240 && two->bounds.y > 240);
    }

    // Orthogonal writing-mode blocks: vertical inside horizontal AND horizontal inside vertical.
    {
        const std::string ortho_h =
            "<style>body,p{margin:0;padding:0;font:16px/20px serif}"
            "#v{writing-mode:vertical-rl;height:120px;margin:8px 0;padding:4px;border:1px solid #123}"
            "#v2{writing-mode:vertical-lr}</style><body>"
            "<p id='h1'>海辺の駅</p>"
            "<p id='v'><ruby>海辺<rt>うみべ</rt></ruby>の小さな駅。<a href='#h2'>春の朝</a>、電車の窓から青い海が見えた。</p>"
            "<p id='v2'>短い縦書</p>"
            "<p id='h2'>終</p></body>";
        Host h;
        FlowCursor cur(ortho_h, "ortho-h", 240, 180, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("ortho-v1"));
        assert(cur.pages_emitted() >= 2 && !cps.empty());
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        for (const auto& cp : cps) {
            Host rh;
            FlowCursor resumed(ortho_h, "ortho-h", 240, 180, rh, resolve);
            resumed.restore(cp, "ortho-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
        bool saw_horiz = false, saw_vert = false;
        for (const auto& c : sc.commands) if (c.kind == CommandKind::Text) {
            if (c.text_axis == TextAxis::Horizontal) saw_horiz = true;
            if (c.text_axis == TextAxis::VerticalUpright) saw_vert = true;
            assert(c.box.x >= -0.01f && c.box.x + c.box.width <= 240.01f);
        }
        assert(saw_horiz && saw_vert && sc.links.size() == 1 && sc.links.front().href == "#h2");
        SceneTextIndex tidx(sc);
        const auto hits = tidx.find_text("春の朝");
        assert(hits.size() == 1);
        const auto quote = tidx.capture_selector(hits.front());
        assert(quote && quote->exact == "春の朝");
        const auto resolved = resolve_text_quote(sc, *quote);
        assert(resolved && tidx.selected_text(resolved->range.start, resolved->range.end) == "春の朝");

        // Horizontal block inside vertical-rl body.
        const std::string ortho_v =
            "<style>html{writing-mode:vertical-rl}body,p{margin:0;padding:0;font:16px/20px serif}"
            "#hz{writing-mode:horizontal-tb;width:100px;margin:0 6px}</style><body>"
            "<p>縦書一</p><p id='hz'>横組<a href='#end'>見出</a></p><p id='end'>縦書二</p></body>";
        Host vh;
        FlowCursor vcur(ortho_v, "ortho-v", 240, 200, vh, resolve);
        const auto vsc = vcur.finish();
        bool vh_horiz = false, vh_vert = false;
        for (const auto& c : vsc.commands) if (c.kind == CommandKind::Text) {
            if (c.text_axis == TextAxis::Horizontal) vh_horiz = true;
            if (c.text_axis == TextAxis::VerticalUpright) vh_vert = true;
        }
        assert(vh_horiz && vh_vert && vsc.links.size() == 1 && vsc.links.front().href == "#end");
        // Multi-block orthogonal container: vertical div with heading + paragraphs inside horizontal body.
        const std::string multi_ortho =
            "<style>body,h2,p,div{margin:0;padding:0;font:16px/20px serif}"
            "#poem{writing-mode:vertical-rl;height:120px;background:#eef;padding:4px}"
            "#poem h2{margin-left:6px;background:#dde}</style><body>"
            "<p>Intro</p>"
            "<div id='poem'><h2 id='pt'>春暁</h2><p id='p1'>春眠不覚暁</p><p id='p2'>処処聞啼鳥</p></div>"
            "<p>Outro</p></body>";
        Host mh;
        FlowCursor mcur(multi_ortho, "multi-ortho", 260, 260, mh, resolve);
        const auto msc = mcur.finish();
        const SceneInteractionIndex mix(msc);
        const auto pt = mix.element_anchor("pt");
        const auto p1 = mix.element_anchor("p1");
        const auto p2 = mix.element_anchor("p2");
        assert(pt && p1 && p2);
        // In vertical-rl, heading starts on the right and subsequent paragraphs progress leftward.
        assert(pt->bounds.x > p1->bounds.x && p1->bounds.x > p2->bounds.x);
        // Large orthogonal container wraps into multiple strips and splits cleanly across pages with checkpoint/resume!
        {
            std::string body_ps;
            for (int i = 0; i < 14; ++i)
                body_ps += "<p id='op" + std::to_string(i) + "'>春の朝青い海が見えた</p>";
            const std::string long_ortho =
                "<style>body,p,div{margin:0;padding:0;font:16px/24px serif}"
                "#longpoem{writing-mode:vertical-rl;height:110px;background:#f2f6ee;"
                "border:1px solid #363;padding:4px}</style><body>"
                "<p>Before</p><div id='longpoem'>" + body_ps + "</div><p id='after'>After</p></body>";
            Host lh;
            std::size_t plans = 0;
            FlowOptions measured;
            measured.paragraph_ready = [&](std::size_t, const ParagraphStats&) { ++plans; };
            FlowCursor lcur(long_ortho, "long-ortho", 180, 180, lh, resolve, measured);
            std::vector<std::vector<std::uint8_t>> cps;
            while (lcur.next()) if (!lcur.done()) cps.push_back(lcur.checkpoint("ortho-split-v1"));
            assert(lcur.pages_emitted() >= 2 && !cps.empty());
            assert(plans == 16); // 14 children and the two surrounding paragraphs.
            const auto raw = serialize_scene(lcur.scene());
            const auto lsc = deserialize_scene(raw);
            for (std::size_t i = 0; i < cps.size(); ++i) {
                Host rh;
                FlowCursor resumed(long_ortho, "long-ortho", 180, 180, rh, resolve);
                resumed.restore(cps[i], "ortho-split-v1");
                assert(resumed.checkpoint("ortho-split-v1") == cps[i]);
                rh.remaining = 1;
                throws<Cancel>([&] { resumed.next(); });
                rh.remaining = -1;
                assert(resumed.checkpoint("ortho-split-v1") == cps[i]);
                if (i + 1 < cps.size()) {
                    assert(resumed.next());
                    assert(resumed.checkpoint("ortho-split-v1") == cps[i + 1]);
                }
                assert(serialize_scene(resumed.finish()) == raw);
            }
            const SceneInteractionIndex lix(lsc);
            assert(lix.element_anchor("op0") && lix.element_anchor("op13") && lix.element_anchor("after"));
            // Strip 2+ progresses downward onto later strip / later page cleanly.
            assert(lix.element_anchor("op13")->bounds.y > lix.element_anchor("op0")->bounds.y);
            assert(lix.element_anchor("after")->bounds.y > lix.element_anchor("op13")->bounds.y);
        }
        // Unsupported nested structures inside orthogonal containers remain explicitly rejected.
        throws<std::invalid_argument>([&] {
            FlowCursor bad("<div style='writing-mode:vertical-rl'><table><tr><td>A</td></tr></table></div>",
                           "bad-ortho", 200, 200, changed, resolve);
            (void)bad.finish();
        });
    }

    // Block/enclosure/inline backgrounds, horizontal & vertical text decorations, and white-space: nowrap.
    for (const std::string direction : {"horizontal-tb", "vertical-rl", "vertical-lr"}) {
        const std::string dec_doc =
            "<style>html{writing-mode:" + direction + "}body,p,div{margin:0;padding:0;font:16px/22px serif}"
            ".card{background:#f0f4ff;padding:4px}"
            ".box{background:#fff8e1;padding:2px}"
            ".hl{background:#ffe082}"
            ".u{text-decoration:underline;text-decoration-color:#1565c0}"
            ".s{text-decoration:line-through;text-decoration-color:#c62828}"
            ".o{text-decoration:overline;text-decoration-color:#2e7d32}"
            ".nw{white-space:nowrap}</style><body>"
            "<div class='card'><p class='box'><span class='hl u'>Alpha</span> "
            "<span class='s'>Beta</span> <span class='o'>Gamma</span> "
            "<span class='nw'>Keep Together</span></p>"
            "<p>Next paragraph line</p></div></body>";
        Host dh;
        FlowCursor dcur(dec_doc, "deco-bg", 140, 140, dh, resolve);
        const auto dsc = dcur.finish();
        std::size_t card_bg = 0, box_bg = 0, hl_bg = 0, deco_u = 0, deco_s = 0, deco_o = 0;
        float keep_pos = -1, together_pos = -1;
        for (const auto& c : dsc.commands) {
            if (c.kind == CommandKind::Fill) {
                if (c.color == 0xfff0f4ff) ++card_bg;
                if (c.color == 0xfffff8e1) ++box_bg;
                if (c.color == 0xffffe082) ++hl_bg;
            }
            if (c.kind == CommandKind::TextDecoration) {
                assert(c.stroke_width >= 1.f && c.path.size() == 6);
                if (c.color == 0xff1565c0) ++deco_u;
                if (c.color == 0xffc62828) ++deco_s;
                if (c.color == 0xff2e7d32) ++deco_o;
            }
            if (c.kind == CommandKind::Text) {
                if (c.text == "Keep") keep_pos = direction == "horizontal-tb" ? c.box.y : c.box.x;
                if (c.text == "Together") together_pos = direction == "horizontal-tb" ? c.box.y : c.box.x;
            }
        }
        assert(card_bg >= 1 && box_bg >= 1 && hl_bg >= 1);
        assert(deco_u >= 1 && deco_s >= 1 && deco_o >= 1);
        assert(keep_pos >= 0 && std::abs(keep_pos - together_pos) < 0.05f);
        // Round-trip through Scene serialization & deserialization.
        const auto raw = serialize_scene(dsc);
        assert(serialize_scene(deserialize_scene(raw)) == raw);
    }

    // Multi-image <figure>: proportional scaling with caption in horizontal & vertical modes.
    for (const std::string direction : {"horizontal-tb", "vertical-rl"}) {
        const std::string fig_doc =
            "<style>html{writing-mode:" + direction + "}body,p,figure,figcaption{margin:0;padding:0;font:16px/20px serif}"
            "svg{display:block;margin:2px auto}</style><body>"
            "<p>Top</p>"
            "<figure id='pair'>"
            "<svg id='s1' xmlns='http://www.w3.org/2000/svg' width='120' height='120' viewBox='0 0 120 120'>"
            "<rect width='120' height='120' fill='#123'/></svg>"
            "<svg id='s2' xmlns='http://www.w3.org/2000/svg' width='120' height='120' viewBox='0 0 120 120'>"
            "<rect width='120' height='120' fill='#456'/></svg>"
            "<figcaption id='fc'>Two plates</figcaption></figure>"
            "<p>Bottom</p></body>";
        Host h;
        FlowCursor cur(fig_doc, "multi-fig", 200, 200, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("mfig-v1"));
        assert(cur.pages_emitted() >= 2 && !cps.empty());
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        for (const auto& cp : cps) {
            Host rh;
            FlowCursor resumed(fig_doc, "multi-fig", 200, 200, rh, resolve);
            resumed.restore(cp, "mfig-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
        const SceneInteractionIndex ix(sc);
        const auto s1 = ix.element_anchor("s1");
        const auto s2 = ix.element_anchor("s2");
        assert(s1 && s2 && s1->bounds.width > 0 && s2->bounds.width > 0);
        // Combined height (240 + margins + caption) exceeds 200px page so both scaled down equally.
        assert(std::abs(s1->bounds.width - s2->bounds.width) < 0.05f);
        assert(std::abs(s1->bounds.height - s2->bounds.height) < 0.05f);
        if (direction == "horizontal-tb") assert(s1->bounds.y + s1->bounds.height <= s2->bounds.y + 0.01f);
        else assert(s2->bounds.x + s2->bounds.width <= s1->bounds.x + 0.01f);
    }

    // Multilingual typography: word-break (keep-all / break-all), line-break,
    // CJK/Latin text-justify (auto / inter-word / inter-character), and vertical hyphenation.
    {
        // word-break: break-all splits an unbroken Latin token across multiple lines.
        const std::string break_all_doc =
            "<style>body,p{margin:0;padding:0;font:16px/20px serif}"
            "p{word-break:break-all}</style><body><p>ABCDEFGHIJKLMNOPQRST</p></body>";
        Host h;
        FlowCursor cur(break_all_doc, "break-all", 60, 200, h, resolve);
        const auto sc = cur.finish();
        float min_y = 1e9f, max_y = -1e9f;
        for (const auto& c : sc.commands)
            if (c.kind == CommandKind::Text && !c.text.empty()) {
                min_y = std::min(min_y, c.box.y);
                max_y = std::max(max_y, c.box.y);
            }
        assert(max_y - min_y >= 15.f);
    }
    {
        // text-justify: inter-character stretches a non-last Latin line to the right margin.
        const std::string justify_doc =
            "<style>body,p{margin:0;padding:0;font:16px/20px serif}"
            "p{text-align:justify;text-justify:inter-character}</style>"
            "<body><p>ALPHA BETA GAMMA DELTA</p></body>";
        Host h;
        FlowCursor cur(justify_doc, "justify-ic", 120, 200, h, resolve);
        const auto sc = cur.finish();
        float first_y = -1, max_right = 0;
        for (const auto& c : sc.commands) {
            if (c.kind != CommandKind::Text || c.text.empty()) continue;
            if (first_y < 0) first_y = c.box.y;
            if (std::abs(c.box.y - first_y) < 1.f)
                max_right = std::max(max_right, c.box.x + c.box.width);
        }
        assert(max_right > 118.f && max_right <= 120.5f);
    }

    // The checkpoint fragment ordinal must agree with the painted prefix,
    // even when an attacker recomputes the transport checksum.
    {
        std::string doc = "<style>body,p,aside{margin:0;font:14px/20px serif}"
                          "aside{float:right;width:100px}</style><aside><p>Heading</p><p>";
        for (int i = 0; i < 70; ++i) doc += "Word ";
        doc += "</p></aside><p>After</p>";
        Host h;
        FlowCursor cur(doc, "sidebar", 260, 120, h, resolve);
        assert(cur.next() && !cur.done());
        const auto saved = cur.checkpoint("sidebar-v1");
        h.remaining = 0;
        throws<Cancel>([&] { cur.next(); });
        h.remaining = -1;
        assert(cur.checkpoint("sidebar-v1") == saved);
        const auto expected = serialize_scene(cur.finish());
        assert(cur.pages_emitted() > 3);
        detail::CheckpointReader reader{saved};
        reader.word(); reader.wide(); reader.word(); reader.word();
        const auto offset = saved.size() - reader.data.size();
        assert(reader.word() == 1);
        for (auto index : {2u, 0xffffffffu}) {
            Host fresh;
            FlowCursor resumed(doc, "sidebar", 260, 120, fresh, resolve);
            detail::CheckpointWriter bad;
            bad.data.assign(saved.begin(), saved.begin() + offset);
            bad.word(index);
            bad.data.insert(bad.data.end(), reader.data.begin(), reader.data.end() - 8);
            bad.wide(detail::checksum(bad.data));
            throws<std::invalid_argument>([&] { resumed.restore(bad.data, "sidebar-v1"); });
            assert(!resumed.pages_emitted() && resumed.scene().commands.empty());
            resumed.restore(saved, "sidebar-v1");
            assert(serialize_scene(resumed.finish()) == expected);
        }
    }

    // Complex floats: multi-block floating sidebar with borders, list, nested image,
    // competing left + right floats, clear: both, leading figcaption, and checkpoint resume.
    for (const std::string direction : {"horizontal-tb", "vertical-rl"}) {
        const std::string float_doc =
            "<style>html{writing-mode:" + direction + "}body,p,aside,div,h3,ul,li,figure,figcaption{"
            "margin:0;padding:0;font:14px/20px serif}"
            "aside.side{float:right;width:110px;box-sizing:border-box;padding:6px;"
            "border:2px solid #2b579a;background:#eef4ff;margin:4px}"
            "aside.side h3{font-size:15px;margin-bottom:4px}"
            "aside.side ul{padding-left:18px;margin-top:4px}"
            "div.leftbox{float:left;width:80px;box-sizing:border-box;padding:4px;"
            "border-left:3px solid #c62828;background:#fff8e1;margin:4px}"
            "figure.lead{margin:6px 0;border:1px solid #444;padding:4px}"
            "p.after{clear:both;margin-top:6px}</style><body>"
            "<aside id='sb' class='side'><h3>Note</h3><p>Alpha beta.</p>"
            "<ul><li>One</li><li>Two</li></ul>"
            "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='24' viewBox='0 0 40 24'>"
            "<rect width='40' height='24' fill='#2b579a'/></svg></aside>"
            "<div id='lb' class='leftbox'><p>Left tag.</p></div>"
            "<p>Body prose flows cleanly between opposing floating sidebars and continues "
            "past the shorter float across pages with full checkpoint determinism.</p>"
            "<p class='after'>Cleared paragraph below both floats.</p>"
            "<figure id='lf' class='lead'><figcaption id='lcap'>Top caption</figcaption>"
            "<svg id='limg' xmlns='http://www.w3.org/2000/svg' width='60' height='36' viewBox='0 0 60 36'>"
            "<rect width='60' height='36' fill='#2e7d32'/></svg></figure></body>";
        Host h;
        FlowCursor cur(float_doc, "complex-float", 280, 170, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("cfloat-v1"));
        assert(cur.pages_emitted() >= 2 && !cps.empty());
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        for (const auto& cp : cps) {
            Host rh;
            FlowCursor resumed(float_doc, "complex-float", 280, 170, rh, resolve);
            resumed.restore(cp, "cfloat-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
        std::size_t sb_bg = 0, sb_border = 0, lb_border = 0, svg_count = 0;
        for (const auto& c : sc.commands) {
            if (c.kind == CommandKind::Fill) {
                if (c.color == 0xffeef4ff) ++sb_bg;
                if (c.color == 0xff2b579a) ++sb_border;
                if (c.color == 0xffc62828) ++lb_border;
            }
            if (c.kind == CommandKind::Svg) ++svg_count;
        }
        assert(sb_bg >= 1 && sb_border >= 4 && lb_border >= 1 && svg_count == 2);
        const SceneInteractionIndex ix(sc);
        const auto sb = ix.element_anchor("sb");
        const auto lb = ix.element_anchor("lb");
        const auto lcap = ix.element_anchor("lcap");
        const auto limg = ix.element_anchor("limg");
        assert(sb && lb && lcap && limg);
        // Leading figcaption must appear before the figure image in block progression order.
        if (direction == "horizontal-tb")
            assert(lcap->bounds.y + lcap->bounds.height <= limg->bounds.y + 0.05f);
        else
            assert(limg->bounds.x + limg->bounds.width <= lcap->bounds.x + 0.05f);
    }

    // Inline <sup>/<sub>, clickable inline image links (<sup><a><svg/></a></sup>),
    // inline image vertical-align (top/bottom/super/sub), and <hr/> thematic breaks.
    for (const std::string direction : {"horizontal-tb", "vertical-rl", "vertical-lr"}) {
        const std::string inline_doc =
            "<style>html{writing-mode:" + direction + "}body,p,hr{margin:0;padding:0;font:16px/24px serif}"
            "sup{font-size:11px;vertical-align:super}sub{font-size:11px;vertical-align:sub}"
            "hr{margin:6px 0;border:0;border-top:2px solid #335577;border-right:2px solid #335577}</style><body>"
            "<p>Base<sup>Up</sup><sub>Dn</sub>"
            "<sup><a id='fn1' href='#n1'><svg xmlns='http://www.w3.org/2000/svg' width='12' height='12' viewBox='0 0 12 12'>"
            "<circle cx='6' cy='6' r='5' fill='#c62828'/></svg></a></sup>"
            "<svg style='vertical-align:bottom' xmlns='http://www.w3.org/2000/svg' width='10' height='10' viewBox='0 0 10 10'>"
            "<rect width='10' height='10' fill='#2e7d32'/></svg></p>"
            "<hr id='sep'/><p id='n1'>Note target paragraph.</p></body>";
        Host h;
        FlowCursor cur(inline_doc, "sup-link-hr", 220, 72, h, resolve);
        std::vector<std::vector<std::uint8_t>> cps;
        while (cur.next()) if (!cur.done()) cps.push_back(cur.checkpoint("suplink-v1"));
        const auto raw = serialize_scene(cur.scene());
        const auto sc = deserialize_scene(raw);
        for (const auto& cp : cps) {
            Host rh;
            FlowCursor resumed(inline_doc, "sup-link-hr", 220, 72, rh, resolve);
            resumed.restore(cp, "suplink-v1");
            assert(serialize_scene(resumed.finish()) == raw);
        }
        float base_pos = -1, up_pos = -1, dn_pos = -1;
        bool has_hr_fill = false;
        for (const auto& c : sc.commands) {
            if (c.kind == CommandKind::Fill && c.color == 0xff335577) has_hr_fill = true;
            if (c.kind == CommandKind::Text) {
                const float pos = direction == "horizontal-tb" ? c.text_baseline : c.text_x;
                if (c.text == "Base") base_pos = pos;
                if (c.text == "Up") up_pos = pos;
                if (c.text == "Dn") dn_pos = pos;
            }
        }
        assert(has_hr_fill && base_pos >= 0 && up_pos >= 0 && dn_pos >= 0);
        if (direction == "horizontal-tb") {
            assert(up_pos < base_pos && dn_pos > base_pos);
        } else {
            // CSS Writing Modes 3 §4.2: line-over is physical right (+x) in both vertical-rl and vertical-lr.
            assert(up_pos > base_pos && dn_pos < base_pos);
        }
        assert(sc.links.size() == 1 && sc.links.front().href == "#n1");
        const SceneInteractionIndex ix(sc);
        assert(ix.element_anchor("fn1") && ix.element_anchor("sep") && ix.element_anchor("n1"));
    }
}
