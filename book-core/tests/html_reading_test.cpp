#if defined(NDEBUG)
#error "Reading tests require assertions"
#endif
#include "book/core/epub_fixed.h"
#include "book/core/html_reading.h"
#include "book/core/reading_behavior.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>

namespace {
using namespace bookcore::html;
using Role = ReadingRole;

struct Host : Platform {
    bool enabled = true;
    std::uint32_t id = 0;
    bool wants_reading_order() const override { return enabled; }
    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    float measure(const std::string& s, std::uint32_t) override { return 8.f * s.size(); }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0, 0, 24, 20}; }
};

std::string speech(const ReadingIndex& index, ReadingOptions options = {}) {
    std::string out;
    for (const auto& item : index.sequence(options)) {
        out.append(item.separator);
        out += item.text;
    }
    return out;
}

void tree() {
    Host host;
    const std::string source = R"(<html lang="en-US"><head><title>No</title></head><body>
      <h1 id="start">Start</h1>
      <div role="heading" aria-level="3" id="named" aria-labelledby="label">Icon</div>
      <div hidden id="label">Maps</div>
      <p id="line">tele<em>phone</em> tele <strong>phone</strong><br/>A <b>B</b> <i>C</i></p>
      <p lang="fr" id="here">à<span aria-hidden="true">IGNORE</span> Paris</p>
      <p id="visible">Public<span style="visibility:hidden">Secret</span>Title</p>
      <h2 id="safe" aria-labelledby="visible">Heading</h2>
      <a id="art" aria-label="Visit" href="#start"><img id="leaf" src="leaf.png" alt="Leaf"></a>
      <a aria-hidden="true" href="secret"><span aria-hidden="false">Never</span></a>
      <img id="ornament" alt="" src="leaf.png">
      <p><ruby>海<rp>(</rp><rt>うみ</rt><rp>)</rp></ruby></p>
      <section role="doc-endnotes"><p>Detail</p><a role="doc-backlink" href="#start">Back</a></section>
      </body></html>)";
    const auto scene = layout(source, "story.xhtml", 640, 640, host);
    const auto copy = deserialize_scene(serialize_scene(scene));
    const ReadingIndex index(copy);
    const auto all = speech(index);
    assert(all.find("telephone tele phone\nA B C") != std::string::npos);
    assert(all.find("à Paris") != std::string::npos);
    for (auto text : {"IGNORE", "No", "Icon", "Never", "Secret", "Leaf", "Detail", "Back", "うみ"})
        assert(all.find(text) == std::string::npos);
    assert(speech(index, {true, true}).find("Detail") != std::string::npos);
    assert(speech(index, {true, true}).find("Back") == std::string::npos);
    assert(speech(index, {true, true}).find("うみ") != std::string::npos);
    assert(speech(index, {true, true}).find("海 うみ") != std::string::npos);
    const auto& heading = index.node(index.find_id("named").value());
    assert(heading.level == 3 && heading.label == "Maps" && heading.role == Role::Heading);
    assert(index.node(index.find_id("safe").value()).label == "PublicTitle");
    assert(!index.find_id("ornament") && !index.find_id("label"));
    auto fragment = index.ranges(*index.find_id("here"));
    assert(fragment.size() == 2 && fragment.front().end.node < fragment.back().start.node);
    assert(index.node(index.at(fragment[0].start).value()).language == "fr");
    assert(!index.at({fragment[0].start.node, 1}));
    const auto link = index.find_id("art").value();
    assert(index.ranges(link).empty() && index.highlights(link).size() == 1);
    assert(index.node(link).href == "#start" && !index.speech_range(link, 0, 1));
    host.enabled = false;
    const auto silent = layout(source, "story.xhtml", 640, 640, host);
    assert(!silent.reading_order && silent.commands.size() == scene.commands.size());
    assert(silent.height == scene.height);
}

void speech_offsets() {
    Host host;
    const std::string source = "<p>  A😀 \n  中 co&shy;operate École</p>";
    const auto scene = layout(source, "a", 250, 320, host, {}, "fr");
    const ReadingIndex index(scene);
    const auto step = index.sequence().at(0);
    assert(step.text == "A😀 中 cooperate École");
    const auto range = [&](auto a, auto b, auto unit) { return index.speech_range(step.node, a, b, unit); };
    const auto utf8 = SpeechUnit::Utf8Bytes, utf16 = SpeechUnit::Utf16Units;
    assert(index.node(step.node).language == "fr");
    assert(!range(1, 2, utf16) && !range(2, 3, utf16) && !range(1, 3, utf8));
    assert(!range(2, 2, utf8) && !range(0, 100, utf8));
    assert(range(1, 5, utf8) == range(1, 3, utf16) && range(1, 3, utf16));
    const auto word = range(6, 15, utf16).value();
    const SceneTextIndex positions(scene);
    assert(positions.selected_text(word.start, word.end) == "co\u00adoperate");
    const auto gap = range(3, 4, utf16).value();
    assert(positions.selected_text(gap.start, gap.end) == " \n  ");
    const auto saved = deserialize_text_quote_selector(serialize_text_quote_selector(
        positions.capture_selector(word).value())).value();
    Host fresh;
    const auto large = deserialize_scene(serialize_scene(layout(source, "a", 520, 320, fresh,
        "p {font-size:27px}", "fr")));
    const auto restored = SceneTextIndex(large).resolve_selector(saved).value();
    const ReadingIndex resumed(large);
    const auto target = resumed.at(restored.range.start).value();
    assert(restored.range == word && resumed.speech_range(target, 6, 15, utf16) == word);
    assert(!resumed.highlights(target).empty());

    Scene long_scene;
    std::string text;
    for (int i = 0; i < 3000; ++i) text += "😀a\t\n 中 ";
    long_scene.text_nodes = {{42, text}};
    auto tree = std::make_shared<ReadingOrder>();
    tree->nodes = {{Role::Document}, {Role::Text, 1, 0, {}, "zh", {}, {},
                   {{42, 0}, {42, static_cast<std::uint32_t>(text.size())}}}};
    long_scene.reading_order = tree;
    const ReadingIndex many(long_scene);
    for (int i = 2999; i >= 0; --i) {
        const auto a = many.speech_range(2, 6*i+4, 6*i+5, utf16).value();
        assert(a.start.offset == 12u*i + 8 && a.end.offset == 12u*i + 11);
        assert(many.speech_range(2, 10*i+6, 10*i+9, utf8) == a);
    }
}

void speech_boundaries() {
    Host host;
    const auto scene = layout(R"(<div>Turn</div><div>left</div><span style="display:block">here.</span>
      <p>tele<span style="display:none"> </span>phone <b>A</b> <em>B</em></p>
      <h2 id="title" aria-labelledby="cap m cap">Title</h2>
      <div id="cap" hidden>Cat<br/>bird</div>
      <div id="m" hidden><math><semantics><mi>x</mi><annotation>PRIVATE</annotation></semantics></math></div>
      <p><math><mfrac><mn>1</mn><mn>2</mn></mfrac></math> of a mile</p>
      <p><math><msup><mi>x</mi><mn>2</mn></msup><mo>+</mo>
        <mroot><mi>y</mi><mn>3</mn></mroot></math></p>)", "speech", 640, 640, host);
    const auto copy = deserialize_scene(serialize_scene(scene));
    const ReadingIndex index(copy);
    assert((speech(index) == "Turn\nleft\nhere.\ntelephone A B\nCat bird x\n"
                             "(1) / (2) of a mile\n(x) ^ (2) + (y) ^ (1 / (3))"));
    const auto steps = index.sequence();
    const auto fraction = std::ranges::find(steps, "(1) / (2)", &ReadingStep::text);
    assert(fraction != steps.end() && index.ranges(fraction->node).size() == 2);
}

void repeated_images() {
    Scene scene;
    auto tree = std::make_shared<ReadingOrder>();
    scene.reading_order = tree;
    tree->nodes = {{Role::Document}};
    for (int i = 0; i < 4096; ++i) {
        const auto id = "tile" + std::to_string(i);
        // Exercise vertical strips and horizontal strips in reverse paint order.
        auto& image = scene.commands.emplace_back();
        image.kind = CommandKind::Image;
        image.text = "tile.png";
        image.box = i < 2048 ? Box{0, 40960.f - 20.f*i, 18, 18}
                             : Box{81920.f - 20.f*i, 0, 18, 18};
        scene.anchors.push_back({id, image.box});
        tree->nodes.push_back({Role::Image, 1, 0, id, {}, id, image.text});
    }
    tree->nodes.push_back({Role::Image, 1, 0, "overlap", {}, "Multiple tiles", "tile.png"});
    scene.anchors.push_back({"overlap", {0, 0, 40, 40}});
    tree->nodes.push_back({Role::Image, 1, 0, {}, {}, "Unknown tile", "tile.png"});
    const ReadingIndex index(scene);
    for (std::uint32_t i = 0; i < scene.commands.size(); ++i)
        assert(index.highlights(2+i).at(0).bounds == scene.commands[i].box);
    assert(index.highlights(4098).empty() && index.highlights(4099).empty());
}

void semantics() {
    Host host;
    const auto doc = layout(R"(<table><tr><th>Port</th><th>Depth</th></tr>
        <tr><th scope="row">Bruges</th><td>3</td></tr></table>
        <ul><li>One</li><li>Two</li></ul><p><math alttext="one half">
        <mfrac><mn>1</mn><mn>2</mn></mfrac></math></p>)", "t", 240, 200, host);
    const auto& nodes = doc.reading_order->nodes;
    assert(std::ranges::count(nodes, Role::ColumnHeader, &ReadingNode::role) == 2);
    assert(std::ranges::count(nodes, Role::RowHeader, &ReadingNode::role) == 1);
    assert(std::ranges::count(nodes, Role::ListItem, &ReadingNode::role) == 2);
    const auto text = speech(ReadingIndex(doc));
    assert(text.find("one half") != std::string::npos && text.find("1") == std::string::npos);
    const auto svg = bookcore::epub::layout_fixed_page(
        "<svg viewBox='20 30 50 80' xml:lang='fr'><title>Mer</title><desc>Au nord.</desc></svg>",
        "chart.svg", "image/svg+xml", host);
    const auto image = deserialize_scene(serialize_scene(svg));
    const ReadingIndex index(image);
    const auto s = index.sequence().at(0);
    assert(s.text == "Mer Au nord." && index.node(s.node).language == "fr");
    assert(index.ranges(s.node).empty() && index.highlights(s.node).at(0).bounds == image.commands[0].box);
}
} // namespace

int main() {
    using bookcore::reading::utterances;
    using bookcore::reading::spread;
    for (int n = 1; n < 200; ++n) for (int padding : {0,1}) {
        int visited = 0, last = -1;
        for (int at = 0; at >= 0;) {
            const auto group = spread(at,n,2,padding);
            assert(group.first == at && group.previous == last);
            for (int i = at; i < n && spread(i,n,2,padding).first == at; ++i) {
                assert(i == visited);
                ++visited;
            }
            last = at;
            at = group.next;
        }
        assert(visited == n);
    }
    const auto parts = utterances(u" 3.14! ”Test.”\n春眠不觉晓。");
    assert(parts.size() == 3 && parts[0].start == 1 && parts[0].end == 6);
    const auto emoji = utterances(u"x🙂y", 2);
    assert(emoji.size() == 3 && emoji[1].start == 1 && emoji[1].end == 3);
    assert(utterances(u"春眠不觉晓，处处闻啼鸟。夜来风雨声", 10).front().end == 6);
    assert(utterances(u"1,234.56 test.", 8).front().end == 8);

    tree();
    speech_offsets();
    speech_boundaries();
    repeated_images();
    semantics();
}
