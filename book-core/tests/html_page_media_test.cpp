#if defined(NDEBUG)
#error "Media tests require assertions"
#endif
#include "book/core/html_pages.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>

namespace {
using namespace bookcore::html;
constexpr float width = 160;
constexpr auto revision = "field-jp-and-images-v1";

struct Cancel {};
struct Host final : Platform {
    std::uint32_t id = 0;
    bool cancel = false;
    std::string cancel_image;
    std::vector<std::string> requests;
    void check_cancelled() const override { if (cancel) throw Cancel{}; }
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string&, std::uint32_t) override { return 0; }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string& src) override {
        requests.push_back(src);
        if (src == cancel_image) throw Cancel{};
        if (src == "invalid") return {0, 0, std::numeric_limits<float>::infinity(), 60};
        if (src == "tall") return {0, 0, 100, 1000};
        return {0, 0, 100, 60};
    }
};

template<class Exception, class Fn> void throws(Fn fn) {
    try { fn(); }
    catch (const Exception&) { return; }
    assert(false);
}

const Box& anchor(const Scene& scene, const std::string& id) {
    const auto match = [&](const auto& a) { return a.id == id; };
    assert(std::count_if(scene.anchors.begin(), scene.anchors.end(), match) == 1);
    return std::find_if(scene.anchors.begin(), scene.anchors.end(), match)->bounds;
}

const Box& text_box(const Scene& scene, const std::string& text) {
    const auto it = std::find_if(scene.commands.begin(), scene.commands.end(), [&](const auto& c) {
        return c.kind == CommandKind::Text && c.text == text;
    });
    assert(it != scene.commands.end());
    return it->box;
}

// Fixtures contain no collapsible whitespace. Check DOM byte coverage in
// addition to visible source order and the number of painted images.
void content(const Scene& scene, float height, const std::string& expected) {
    std::string actual;
    std::map<std::uint32_t, std::uint32_t> consumed;
    for (const auto& c : scene.commands) {
        const auto& b = c.box;
        assert(b.x >= 0 && b.y >= 0 && b.x + b.width <= width + .001f);
        assert(b.y + b.height <= (std::floor(b.y / height) + 1) * height + .001f);
        assert(b.y + b.height <= scene.height + .001f);
        if (c.kind == CommandKind::Image) {
            assert(!c.text_node && !c.source_begin && !c.source_end);
            assert(b.width > 0 && b.height > 0);
            actual += "[" + c.text + "]";
        } else if (c.kind == CommandKind::Text) {
            assert(c.text_node && c.source_begin == consumed[c.text_node] && c.source_end > c.source_begin);
            consumed[c.text_node] = c.source_end;
            const auto it = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                [&](const auto& node) { return node.id == c.text_node; });
            assert(it != scene.text_nodes.end());
            assert(it->text.substr(c.source_begin, c.source_end - c.source_begin) == c.text);
            actual += c.text;
        }
    }
    assert(actual == expected);
}

struct Chapter {
    const FontResolver& fonts;
    std::string body;
    float height = 100;
    ParagraphStrategy strategy = ParagraphStrategy::Greedy;

    PageCursor open(Host& host, PageOptions options = {}) const {
        options.paragraph = strategy;
        const auto source = "<style>body,p,figure,figcaption,img{margin:0;padding:0;"
                            "font:16px/20px serif;orphans:1;widows:1}</style><body>" + body + "</body>";
        return PageCursor(source, "media.xhtml", width, height, host, fonts, options);
    }

    Scene verify(const std::string& expected) const {
        Host baseline;
        const auto scene = open(baseline).finish();
        content(scene, height, expected);
        const auto reference = serialize_scene(scene);
        Host host;
        auto cursor = open(host);
        while (cursor.next() && !cursor.done()) {
            const auto page = cursor.pages_emitted();
            assert(page < 32);
            const auto saved = cursor.checkpoint(revision);
            Host fresh;
            auto resumed = open(fresh);
            throws<std::invalid_argument>([&] { resumed.restore(saved, "field-jp-and-images-v2"); });
            assert(!resumed.pages_emitted() && resumed.scene().commands.empty());
            resumed.restore(saved, revision);
            assert(resumed.pages_emitted() == page && resumed.checkpoint(revision) == saved);
            fresh.cancel = true;
            throws<Cancel>([&] { resumed.next(); });
            assert(resumed.pages_emitted() == page && resumed.checkpoint(revision) == saved);
            fresh.cancel = false;
            assert(serialize_scene(resumed.finish()) == reference);
        }
        assert(cursor.done() && serialize_scene(cursor.scene()) == reference);
        return scene;
    }
};

void atomic_figure(const FontResolver& fonts) {
    // Image plus caption exactly fits below A. One extra unit of caption
    // spacing moves both to the next page without shrinking the image.
    for (int gap : {0, 1}) {
        Chapter sample{fonts, "<p>A</p><figure id='plate'><img id='photo' src='ordinary' style='display:block'/>"
            "<figcaption id='cap' style='margin-top:" + std::to_string(gap) +
            "px'>C</figcaption></figure><p>D</p>"};
        const auto scene = sample.verify("A[ordinary]CD");
        const float y = gap ? 100 : 20;
        assert((anchor(scene, "photo") == Box{0, y, 100, 60}));
        assert((anchor(scene, "plate") == Box{0, y, width, 80.f + gap}));
        assert((anchor(scene, "cap") == Box{0, y + 60 + gap, width, 20}));
        assert(text_box(scene, "D").y >= (gap ? 200 : 100));
    }
    Chapter tall{fonts, "<figure id='plate' style='width:120px;margin:3px;padding:4px'>"
        "<img id='photo' src='tall' style='display:block;margin:0 auto'/><figcaption id='cap' style='margin-top:6px'>C</figcaption>"
        "</figure><p>Z</p>"};
    const auto page = tall.verify("[tall]CZ");
    const auto& photo = anchor(page, "photo");
    // The figure's margins do not take room from a page it fills.
    assert(std::abs(photo.height - 66) < .001f && std::abs(photo.width * 10 - photo.height) < .001f);
    assert(std::abs(photo.x + photo.width / 2 - 67) < .001f && photo.y == 4);
    assert((anchor(page, "cap") == Box{7, 76, 120, 20}));
    Host host;
    PageOptions scrolling;
    scrolling.continuous = true;
    const auto scroll = tall.open(host, scrolling).finish();
    assert(anchor(scroll, "photo").height == 1000 && scroll.height >= 1060);
}

void float_pages(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter pair{fonts, "<img id='first' src='left' style='float:left;width:48px;height:60px;margin-right:4px'/>"
        "<img id='second' src='right' style='float:right;width:44px;height:80px;margin-left:4px'/>"
        "<p>A</p><p>B</p><p style='clear:left'>C</p><p style='clear:right'>D</p><p>E</p>", 100, strategy};
    const auto scene = pair.verify("[left][right]ABCDE");
    assert((anchor(scene, "first") == Box{0, 0, 48, 60}));
    assert((anchor(scene, "second") == Box{116, 0, 44, 80}));
    assert(text_box(scene, "A").x == 52 && text_box(scene, "B").x == 52);
    assert(text_box(scene, "C").x == 0 && text_box(scene, "C").y >= 60);
    assert(text_box(scene, "D").y >= 80 && text_box(scene, "E").y >= 100);

    std::string text;
    for (int i = 0; i < 24; ++i) text += "海辺の駅から";
    Chapter wrapped{fonts, "<img id='float' src='float' style='float:left;width:80px;height:60px'/>"
        "<p id='wrap'>" + text + "</p>", 80, strategy};
    const auto long_scene = wrapped.verify("[float]" + text);
    assert(long_scene.height >= 3 * wrapped.height);
    bool beside = false, below = false, resumed = false;
    for (const auto& c : long_scene.commands) {
        if (c.kind != CommandKind::Text) continue;
        if (c.box.y < 60) { assert(c.box.x >= 80); beside = true; }
        if (c.box.x == 0 && c.box.y >= 60 && c.box.y < 80) below = true;
        if (c.box.x == 0 && c.box.y >= 80 && c.box.y < 100) resumed = true;
    }
    assert(beside && below && resumed);
    Host first, restart;
    auto cursor = wrapped.open(first);
    assert(cursor.next() && !cursor.done());
    const auto saved = cursor.checkpoint(revision);
    auto cold = wrapped.open(restart);
    restart.cancel = true;
    throws<Cancel>([&] { cold.restore(saved, revision); });
    assert(cold.scene().commands.empty() && cold.scene().anchors.empty() && !cold.pages_emitted());
    restart.cancel = false;
    cold.restore(saved, revision);
    assert(serialize_scene(cold.finish()) == serialize_scene(long_scene));

    // A rounded scale used to multiply 149 back to more than a full
    // page. The exclusion must use the actual width of the reduced image.
    Chapter full{fonts, "<img id='large' src='large' style='float:left;width:125px;height:149px'/>"
                        "<p>X</p>", 100, strategy};
    const auto filled = full.verify("[large]X");
    const auto& large = anchor(filled, "large");
    assert(large.height == 100 && std::abs(large.width * 149 - 12500) < .01f);
    assert(text_box(filled, "X").x == large.width);

    // A deferred leading image shares its new page with the paragraph's
    // padding. It can use 92 units, even though the previous gap was 20.
    Chapter padded{fonts, "<p>A<br/>B<br/>C<br/>D</p><p style='padding-top:8px'>"
                          "<img id='pic' src='pic' style='float:left;width:125px;height:159px'/>E</p>",
                          100, strategy};
    const auto moved = padded.verify("ABCD[pic]E");
    const auto& picture = anchor(moved, "pic");
    assert(picture.y == 108 && picture.height == 92 && std::abs(picture.width * 159 - 11500) < .01f);
    assert(text_box(moved, "E").x == picture.width);

    Chapter indent{fonts, "<img src='rock' style='float:left;width:80px;height:65px'/>"
                          "<p style='text-indent:18px'>ABCDEFG</p>", 100, strategy};
    const auto indented = indent.verify("[rock]ABCDEFG");
    assert(text_box(indented, "ABCDEFG").x == 18 && text_box(indented, "ABCDEFG").y >= 65);

    // The first word fits at full width but not in the eight remaining units.
    // When the float reaches the page bottom, the next page starts unindented.
    for (float h : {100.f, 40.f}) {
        Chapter narrow{fonts, "<img src='edge' style='float:left;width:152px;height:40px'/>"
                             "<p>Reading</p>", h, strategy};
        const auto result = narrow.verify("[edge]Reading");
        const auto& word = text_box(result, "Reading");
        assert(word.x == 0 && word.y >= 40 && word.y < 60);
    }
}

void cancel_media(const FontResolver& fonts) {
    Chapter sample{fonts, "<p style='break-after:page'>A</p><figure id='first'><img src='one'/></figure>"
                          "<figure id='second'><img src='two' style='width:20px'/></figure>"
                          "<p style='break-before:page'>B</p>"};
    const auto expected = sample.verify("A[one][two]B");
    Host host;
    LayoutStage cancel_at = LayoutStage::PreviewLayoutFrontier;
    PageOptions options;
    options.stage_ready = [&](LayoutStage stage) { if (stage == cancel_at) throw Cancel{}; };
    auto cursor = sample.open(host, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(cursor.scene().commands.empty() && cursor.scene().anchors.empty());
    cancel_at = LayoutStage::FullPaintComplete;
    assert(cursor.next() && !cursor.done());
    assert(host.requests.empty()); // The later images have not been opened.
    const auto before = cursor.checkpoint(revision);
    host.cancel_image = "two";
    throws<Cancel>([&] { cursor.next(); });
    assert(std::find(host.requests.begin(), host.requests.end(), "one") != host.requests.end());
    assert(cursor.checkpoint(revision) == before && cursor.scene().anchors.empty());
    host.cancel_image.clear();
    assert(cursor.next() && cursor.pages_emitted() == 2 && !cursor.done());
    const auto after = cursor.checkpoint(revision);
    Host cold;
    auto resumed = sample.open(cold);
    resumed.restore(after, revision);
    assert(serialize_scene(resumed.finish()) == serialize_scene(expected));
    assert(cold.requests.empty()); // Restoring past both figures skips their resources.
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.done() && cursor.checkpoint(revision) == after);
    cancel_at = LayoutStage::PreviewLayoutFrontier;
    assert(serialize_scene(cursor.finish()) == serialize_scene(expected));
}

void inline_images(const FontResolver& fonts) {
    Host host;
    Chapter zero{fonts, "<p><img src='icon' style='width:0;height:20px'/></p>"};
    assert(std::ranges::none_of(zero.open(host).finish().commands,
                                [](const auto& c) { return c.kind == CommandKind::Image; }));
    Chapter invalid{fonts, "<p><img src='invalid'/></p>"};
    // An unusable size counts as a missing picture, never as a failed chapter.
    const auto blank = invalid.open(host).finish();
    assert(blank.warnings == std::vector<std::string>{"Missing image: invalid"});
    assert(std::ranges::none_of(blank.commands, [](const auto& c) { return c.kind == CommandKind::Image; }));

    // A checkpoint can end at an image with no selectable source bytes.
    Chapter icon{fonts, "<p>A<img id='inline' src='icon' style='width:12px;height:12px'/>"
                        "<br/>B<br/>C</p>", 24};
    const auto inline_scene = icon.verify("A[icon]BC");
    assert(anchor(inline_scene, "inline").y < 24 && text_box(inline_scene, "B").y >= 24);

    for (std::string align : {"baseline", "middle", "text-top", "text-bottom"}) {
        Chapter tall{fonts, "<p>A<img id='inline' src='tall' style='vertical-align:" + align +
                            "'/>B</p><p>C</p>"};
        const auto scene = tall.verify("A[tall]BC");
        const auto& image = anchor(scene, "inline");
        assert(image.height > 80 && image.height <= 100 && std::abs(image.width * 10 - image.height) < .001f);
        assert(text_box(scene, "A").y < 100 && text_box(scene, "B").y < 100);
    }
}

// A picture in a float shrinks to what the frame leaves of the page. The
// text still stands beside it.
void framed_float(const FontResolver& fonts, ParagraphStrategy strategy) {
    const std::string picture = "<img id='pic' src='tall' style='width:20px'/>";
    for (const auto& body : {picture, "<div style='padding:3px 0'>" + picture + "</div>"}) {
        Chapter chapter{fonts, "<div style='float:right;width:20px;margin:4px 0 8px 6px;padding:2px 0'>" + body +
                               "</div><p>A</p>"};
        chapter.strategy = strategy;
        Host host;
        const auto scene = chapter.open(host).finish();
        assert(scene.warnings.empty());
        const auto& image = anchor(scene, "pic");
        assert(image.height > chapter.height * .6f && image.y + image.height <= chapter.height - 10);
        assert(std::abs(image.width * 10 - image.height) < .01f);
        assert(text_box(scene, "A").y < image.y + image.height && text_box(scene, "A").x < image.x);
    }
}
}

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
    atomic_figure(fonts);
    for (const auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized})
        float_pages(fonts, strategy), framed_float(fonts, strategy);
    cancel_media(fonts);
    inline_images(fonts);
}
