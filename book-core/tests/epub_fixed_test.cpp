#if defined(NDEBUG)
#error "Fixed layout tests require assertions"
#endif

#include "book/core/epub_fixed.h"
#include "book/core/html_scene_cache.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>

namespace {
using namespace bookcore;
using namespace bookcore::epub;
using namespace bookcore::html;
using Side = PageSpread;
constexpr FixedViewport tall{399, 739}, wide{1200, 721};

struct Host final : Platform {
    std::uint32_t id = 0;
    std::vector<std::string> loaded;
    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    float measure(const std::string& s, std::uint32_t) override { return 8.f * s.size(); }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string& path) override {
        loaded.push_back(path);
        if (path == "OPS/styles/main sheet.css")
            return "@charset \"UTF-8\"; @import 'base.css'; text {font-size:5px}";
        if (path == "OPS/styles/base.css")
            return "@import url(main%20sheet.css); g > text {fill:blue}/* </style> */";
        if (path == "OPS/alt;map.css") return "rect {fill:blue}";
        return {};
    }
    Box image_size(const std::string&) override { return {0, 0, 10, 10}; }
};

template<class F> void reject(F test) {
    bool rejected = false;
    try { test(); } catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
}

Publication book(std::size_t count) {
    Publication p;
    p.spine.resize(count);
    for (auto& item : p.spine) item.rendition.layout = RenditionLayout::PrePaginated;
    return p;
}

void svg_imports() {
    Host host;
    const auto page = layout_fixed_page(R"XML(<svg viewBox="0 0 200 100">
        <style> /* local */ @import url('styles/main%20sheet.css') screen;
        @import url(https://example.org/blocked); @import "../../escape.css";
        @import "print.css" print; text {fill:black}</style>
        <text id="caption">Hello</text></svg>)XML", "OPS/chart.svg", "image/svg+xml", host);
    assert((host.loaded == std::vector<std::string>{"OPS/styles/main sheet.css", "OPS/styles/base.css"}));
    assert(page.warnings.size() == 4);
    const auto& src = page.svgs.front().source;
    assert(src.find("g &gt; text") < src.find("font-size:5px"));
    assert(src.find("font-size:5px") < src.find("fill:black"));
    assert(src.find("&lt;/style&gt;") != std::string::npos && src.find("@import") == std::string::npos);
    assert(deserialize_scene(serialize_scene(page)).svgs.front().source == src);
    host.loaded.clear();
    const auto screen = layout_fixed_page(R"XML(<svg viewBox="0 0 60 60">
        <style media="print">@import url(print.css); text {fill:red}</style>
        <style media="screen">@import url(alt;map.css)</style>
        <rect width="60" height="60"/></svg>)XML", "OPS/chart.svg", "image/svg+xml", host);
    assert(host.loaded == std::vector<std::string>{"OPS/alt;map.css"});
    assert(screen.svgs.front().source.find("fill:blue") != std::string::npos);
    assert(screen.svgs.front().source.find("fill:red") == std::string::npos);
}

void spreads() {
    assert(!RenditionPlan(book(0), tall).first());
    assert(RenditionPlan(book(1), wide).view(0).pages[0].side == Side::Center);
    auto b = book(8);
    b.spine[2].linear = false;
    b.spine[4].rendition.side = Side::Center;
    b.spine[7].rendition.spread = RenditionSpread::None;
    for (bool rtl : {false, true}) {
        b.page_progression = rtl ? PageProgression::RightToLeft : PageProgression::LeftToRight;
        const auto first = rtl ? Side::Right : Side::Left, last = rtl ? Side::Left : Side::Right;
        b.spine[0].rendition.side = last;
        const RenditionPlan p(b, wide);
        assert(p.first() == 0 && p.view(0).next == 1 && !p.view(0).previous);
        assert((p.view(0).pages == std::vector<SpineSlot>{{0, last}}));
        assert(&p.view(1) == &p.view(3));
        assert((p.view(1).pages == std::vector<SpineSlot>{{1, first}, {3, last}}));
        assert(p.view(3).next == 4 && p.view(3).previous == 0);
        assert((p.view(2).pages == std::vector<SpineSlot>{{2, Side::Center}}));
        assert((p.view(4).pages == std::vector<SpineSlot>{{4, Side::Center}}));
        assert((p.view(5).pages == std::vector<SpineSlot>{{5, first}, {6, last}}));
        assert((p.view(7).pages == std::vector<SpineSlot>{{7, Side::Center}}));
        assert(!p.view(7).next && p.view(7).previous == 5);
        const RenditionPlan portrait(b, tall);
        assert(portrait.view(1).next == 3 && portrait.view(3).previous == 1);
        assert(portrait.view(2).next == 3 && portrait.view(2).previous == 1);
        assert(portrait.view(1).pages.front().side == Side::Center);
        assert(RenditionPlan(b, tall, SpreadPreference::Facing).view(1).pages.size() == 2);
        assert(RenditionPlan(b, wide, SpreadPreference::Single).view(1).pages.size() == 1);
    }
    b = book(4);
    const RenditionPlan consecutive(b, wide);
    assert((consecutive.view(0).pages == std::vector<SpineSlot>{{0, Side::Left}, {1, Side::Right}}));
    assert((consecutive.view(3).pages == std::vector<SpineSlot>{{2, Side::Left}, {3, Side::Right}}));
    b.spine[1].rendition.side = Side::Left;
    assert(RenditionPlan(b, wide).view(0).pages.front().side == Side::Right);
    b = book(7);
    b.spine[0].rendition.side = Side::Left;
    b.spine[1].rendition.side = Side::Left;
    b.spine[3].rendition.layout = RenditionLayout::Reflowable;
    b.spine[3].rendition.side = Side::Left;
    b.spine[5].rendition.spread = RenditionSpread::Both;
    b.spine[6].rendition.spread = RenditionSpread::Both;
    const RenditionPlan p(b, wide);
    assert(p.view(0).pages.size() == 1 && p.view(0).pages.front().side == Side::Left);
    assert(p.view(1).pages.size() == 2 && p.view(1).next == 3);
    assert(!p.view(3).fixed && p.view(3).pages.front().side == Side::Left && p.view(3).next == 4);
    assert(p.view(4).fixed && p.view(4).previous == 3);
    assert(RenditionPlan(b, tall).view(5).pages.size() == 2);
    b.spine[5].rendition.spread = RenditionSpread::Landscape;
    assert(RenditionPlan(b, tall).view(5).pages[0].side == Side::Center);
    auto mixed = book(4);
    for (auto i : {1, 2}) {
        mixed.spine[i].rendition.layout = RenditionLayout::Reflowable;
        mixed.spine[i].media_type = "image/svg+xml";
    }
    const auto plan = RenditionPlan(mixed, wide, SpreadPreference::Facing);
    for (auto i : {0u, 1u, 2u, 3u}) {
        assert(plan.view(i).fixed);
        assert((plan.view(i).pages == std::vector<SpineSlot>{{i, Side::Center}}));
    }
    assert(plan.view(1).next == 2 && plan.view(2).previous == 1);
}

void geometry() {
    auto b = book(4);
    b.spine[0].rendition.side = Side::Right;
    const RenditionPlan plan(b, wide);
    const std::array<FixedViewport,2> unequal{{{420, 600}, {720, 640}}};
    for (int i = 32; i < 2049; ++i) {
        const FixedViewport target{float(i), 643};
        const auto both = compose_fixed_view(plan.view(1), target, unequal);
        const auto& l = both[0];
        const auto& r = both[1];
        const auto mid = r.destination.x;
        assert(l.scale == r.scale && l.destination.x + l.destination.width == mid);
        assert(!l.unproject(mid, 320) && r.unproject(mid, 320));
        assert(!l.unproject(-1, 320) && !r.unproject(mid, -1));
        for (const auto& f : both) {
            const auto box = f.project({-10, 12, 110, 1000});
            assert(box && box->x == f.destination.x);
            assert(box->height == (f.source.height - 12) * f.scale);
            const auto point = f.unproject(box->x + box->width / 2, box->y + box->height / 2);
            assert(point && std::abs(point->x - 50) < .002f &&
                   std::abs(point->y - (f.source.height + 12) / 2) < .002f);
            assert(!f.project({f.source.width, 0, 200, 20}));
            assert(!f.unproject(std::numeric_limits<float>::quiet_NaN(), 10));
        }
    }
    const std::array<FixedViewport,1> one{{{480, 640}}};
    auto cover = compose_fixed_view(plan.view(0), wide, one).front();
    assert(cover.destination.x == wide.width / 2 && !cover.unproject(20, 300));
    reject([&] { (void)compose_fixed_view(plan.view(0), wide, unequal); });
    reject([&] { (void)compose_fixed_view(plan.view(1), wide, one); });
    reject([&] { (void)compose_fixed_view(plan.view(0), {0,1}, one); });
    reject([&] { (void)RenditionPlan(b, {1, INFINITY}); });
}

void author_space() {
    Host h;
    const std::string src = "<html><head><meta name='viewport' content='width=480,height=640'/>"
        "<style>body{margin:0}p{margin:0;position:absolute;left:25%;top:100px;width:200px;break-after:page}"
        "</style></head><body><p id='a'><a href='b.xhtml#next'>Cranes</a></p>"
        "<div style='position:absolute;left:470px;top:610px;width:100px;height:300px;background:red'></div>"
        "</body></html>";
    auto scene = layout_fixed_page(src, "a.xhtml", "application/xhtml+xml", h);
    assert(scene.width == 480 && scene.height == 640 && scene.fragmentation_breaks.size() == 2);
    const auto bytes = serialize_scene(scene);
    auto restored = deserialize_scene(bytes);
    assert(bytes == serialize_scene(restored));
    SceneTextIndex text(restored);
    SceneInteractionIndex links(restored);
    assert(links.element_anchor("a") && links.element_anchor("a")->bounds.x == 120);
    assert(!restored.links.empty());
    const auto range = text.find_text("Cranes").at(0);
    const auto alternate = layout_fixed_page(
        "<x:html xmlns:x='http://www.w3.org/1999/xhtml'><x:head><x:meta name='viewport' "
        "content='width=480,height=640'/><x:title>Not body text</x:title>"
        "<x:style>p{position:absolute;left:120px;top:100px;margin:0}</x:style></x:head>"
        "<x:body><x:p id='b'>Wings</x:p></x:body></x:html>", "b.xhtml", "application/xhtml+xml", h);
    assert(alternate.anchors.size() == 1 && alternate.anchors[0].bounds.x == 120);
    assert(std::ranges::count(alternate.commands, CommandKind::Text, &Command::kind) == 1);
    auto pair = book(2);
    pair.page_progression = PageProgression::RightToLeft;
    const auto positions = compose_fixed_view(RenditionPlan(pair, wide).view(0), wide,
                                             std::array{FixedViewport{480, 640}, FixedViewport{480, 640}});
    const std::array<const Scene*, 2> scenes{&restored, &alternate};
    const FixedViewIndex index(positions, scenes);
    const auto middle = [](Box b) { return FixedPoint{b.x + b.width/2, b.y + b.height/2}; };
    const auto a = middle(*positions[0].project(restored.links.front().bounds));
    const auto c = middle(*positions[1].project(std::ranges::find(alternate.commands, CommandKind::Text,
                                                                 &Command::kind)->box));
    assert(a.x > c.x && index.hit_test(a)->link->href == "b.xhtml#next");
    assert(!index.hit_test({0, 0}) && index.select({0, 0}, a).empty());
    const auto forward = index.select(a, c), reverse = index.select(c, a);
    assert(forward.size() == 2 && reverse.size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        assert(forward[i].spine_index == i && forward[i].range == reverse[i].range);
        assert(!forward[i].text.empty() && forward[i].text == reverse[i].text);
        assert(forward[i].text.find("Not body") == std::string::npos);
    }
    for (auto screen : {tall, wide, FixedViewport{320, 240}, FixedViewport{1401, 1281}}) {
        const auto p = RenditionPlan(book(1), screen);
        const auto f = compose_fixed_view(p.view(0), screen, std::array{FixedViewport{480, 640}}).front();
        auto selection = f.selection(text, range);
        assert(!selection.empty());
        const auto& box = selection.front();
        auto pos = f.unproject(box.x + box.width/2, box.y + box.height/2);
        assert(pos && links.hit_test_link(pos->x, pos->y)->href == "b.xhtml#next");
        assert(text.hit_test(pos->x, pos->y, 0));
        assert(!f.unproject(f.destination.x, f.destination.y + f.destination.height));
    }
    const std::string svg = "<svg viewBox='-100 70 150 80'><path d='M-20 70H50V120Z'/></svg>";
    const auto image = layout_fixed_page(svg, "b.svg", " IMAGE/SVG+XML; charset=utf-8", h);
    const auto svg_cache = deserialize_scene(serialize_scene(image));
    assert(svg_cache.width == 150 && svg_cache.height == 80 && svg_cache.commands.size() == 1);
    assert(svg_cache.svgs[0].base == "b.svg" && svg_cache.svgs[0].source == svg);
}

// A page that does not give its size in numbers is still shown.
void unsized_pages() {
    Host h;
    const auto page = [&](const std::string& head, const std::string& body, FixedViewport display = {400, 800},
                          const char* type = "application/xhtml+xml", bool guessed = true) {
        FixedFonts fonts;
        fonts.display = display;
        const auto source = *type == 'a' ? "<html><head><style>body{margin:0}</style>" + head + "</head><body>" + body + "</body></html>" : body;
        const auto scene = layout_fixed_page(source, "a.xhtml", type, h, {}, {}, {}, fonts);
        assert(scene.warnings.size() == guessed &&
               (!guessed || scene.warnings[0].find("does not give its size") != std::string::npos));
        return FixedViewport{scene.width, scene.height};
    };
    const auto meta = [](const std::string& value) { return "<meta name='viewport' content='" + value + "'/>"; };
    assert((page(meta("width=device-width, height=device-height"), "<p>A</p>") == FixedViewport{400, 800}));
    assert((page(meta("width=600, height=device-height"), "<p>A</p>") == FixedViewport{600, 1200}));
    assert((page(meta("width=-1, height=500"), "<p>A</p>") == FixedViewport{250, 500}));
    assert((page("", "<p>A</p>", {}) == FixedViewport{768, 1024}));
    // Scanned pages: the only picture is the page.
    assert((page("", "<div><img src='a.jpg'/></div>") == FixedViewport{10, 10}));
    assert((page("", "<img src='a.jpg'/><img src='b.jpg'/>") == FixedViewport{400, 800}));
    assert((page("", "<svg width='30px' height='20'/>", {400, 800}, "image/svg+xml", false) == FixedViewport{30, 20}));
    assert((page("", "<svg width='100%'/>", {400, 800}, "image/svg+xml") == FixedViewport{400, 800}));
}
} // namespace

int main() {
    svg_imports();
    spreads();
    geometry();
    author_space();
    unsized_pages();
}
