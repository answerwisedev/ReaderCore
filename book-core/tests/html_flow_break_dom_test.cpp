#if defined(NDEBUG)
#error "Flow fragmentation tests require assertions"
#endif
#include "../src/html_flow_input.h"
#include "../src/html_flow_model.h"

#include <cassert>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using flow::Block;

struct Host final : Platform {
    std::uint32_t id = 0;
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string& s, std::uint32_t) override { return 8.f * s.size(); }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0, 0, 32, 32}; }
};

std::string source(const std::string& body, const std::string& css) {
    return "<!doctype html><html><head><style>"
           "body,p,div,h1,h2,h3,h4,h5,h6{margin:0;font:16px/20px serif;orphans:1;widows:1}" +
           css + "</style></head><body>" + body + "</body></html>";
}

std::vector<Block> parse(const std::string& body, const std::string& css = "", const std::string& reader = "") {
    Host host;
    std::vector<Block> result;
    detail::with_flow_document(source(body, css), "breaks.xhtml", 200, 120, host, reader, "en", {},
        [&](const auto& root, Scene&& scene, const auto&) {
            result = flow::read_model(root, scene, host, "breaks.xhtml", {}, 200, 120).blocks;
            assert(scene.warnings.empty());
        });
    return result;
}

void headings() {
    const auto blocks = parse("<h1>A</h1><h2>B</h2><h3>C</h3><h4>D</h4><h5>E</h5><h6>F</h6><p>G</p>");
    assert(blocks.size() == 7);
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const auto& b = blocks[i];
        assert(b.heading == (i < 6) && b.avoid_inside == b.heading && b.avoid_after == b.heading);
        assert(!b.avoid_before && !b.force_before && !b.force_after);
    }

    const auto reset = parse("<h1>A</h1><h2>B</h2><h3>C</h3><h4>D</h4><h5>E</h5><h6>F</h6>",
        "h1{break-after:auto} h2{page-break-inside:auto}"
        "h3{break-inside:initial;page-break-after:unset}"
        "h4{page-break-after:always;break-before:avoid-page}"
        "h5{page-break-after:auto !important;break-after:avoid}",
        "h6{break-after:auto;break-inside:auto}");
    assert(!reset[0].avoid_after && reset[0].avoid_inside);
    assert(reset[1].avoid_after && !reset[1].avoid_inside);
    assert(!reset[2].avoid_after && !reset[2].avoid_inside);
    assert(reset[3].avoid_before && reset[3].force_after && !reset[3].avoid_after);
    assert(!reset[4].avoid_after && reset[4].avoid_inside);
    assert(!reset[5].avoid_after && !reset[5].avoid_inside);

    // Rich HTML must continue to honor explicit fragmentation declarations,
    // with no new heading policy leaking into the continuous render tree.
    const auto rich = [](const std::string& css) {
        Host host;
        return layout(source("<h2>Hi<br/>Tide</h2><p>End</p>", css),
                      "rich.xhtml", 200, 120, host).fragmentation_breaks;
    };
    const auto normal = rich("");
    assert(normal == rich("h2{break-after:auto;break-inside:auto}"));
    assert(normal != rich("h2{break-after:avoid;break-inside:avoid}"));
}

void cascade() {
    const auto blocks = parse("<p>A</p><div>B</div><p id='legacy'>C</p><p id='modern'>D</p>"
        "<p style='page-break-after:always;break-after:auto;break-before:right'>E</p>",
        "body{--keep:avoid-page;break-after:avoid}p{page-break-before:var(--keep)}"
        "div{break-before:page;page-break-before:avoid;break-after:inherit}"
        "#legacy{break-after:avoid-page;page-break-after:left;page-break-inside:avoid}"
        "#modern{page-break-before:always;break-before:avoid;break-after:verso;break-inside:avoid-page}");
    assert(blocks.size() == 5);
    assert(blocks[0].avoid_before && !blocks[0].avoid_after && !blocks[0].heading);
    assert(blocks[1].avoid_before && !blocks[1].force_before && blocks[1].avoid_after);
    assert(blocks[2].force_after && !blocks[2].avoid_after && blocks[2].avoid_inside);
    assert(blocks[3].avoid_before && !blocks[3].force_before && blocks[3].force_after && blocks[3].avoid_inside);
    assert(blocks[4].force_before && !blocks[4].avoid_before && !blocks[4].force_after && !blocks[4].avoid_after);
}

void wrappers() {
    const auto blocks = parse("<img src='a'/><figure><img src='b'/></figure>"
        "<table><tr><td>Grid</td></tr></table>"
        "<table><caption>Chart</caption><tr><td>Sea</td></tr></table>",
        "img,figure,table{break-before:avoid;break-after:avoid-page;page-break-inside:avoid}"
        "caption{page-break-before:always}");
    assert(blocks.size() == 5);
    for (int i = 0; i < 3; ++i)
        assert(blocks[i].avoid_before && blocks[i].avoid_after && blocks[i].avoid_inside && !blocks[i].heading);
    assert(blocks[3].force_before && !blocks[3].avoid_before && blocks[3].avoid_inside && blocks[3].avoid_after);
    assert(!blocks[4].force_before && !blocks[4].avoid_before && blocks[4].avoid_after && blocks[4].table);

    const auto split = parse("<table><caption>Split</caption><tr><td>Sea</td></tr></table>",
        "table{break-before:avoid;break-inside:avoid}caption{break-inside:auto;break-after:page}");
    assert(split[0].avoid_before && !split[0].avoid_inside && split[0].force_after && !split[0].avoid_after);
    assert(!split[1].avoid_before && split[1].avoid_inside);

    const auto lifted = parse("<p><img src='a'/>After</p><p>Before<img src='b'/>After</p>",
        "img{float:left}p{page-break-before:avoid;break-after:avoid}");
    assert(lifted.size() == 5);
    assert(lifted[0].figure && lifted[0].avoid_before && !lifted[0].avoid_after);
    assert(!lifted[1].avoid_before && lifted[1].avoid_after);
    assert(lifted[2].avoid_before && !lifted[2].avoid_after);
    assert(lifted[3].figure && !lifted[3].avoid_before && !lifted[3].avoid_after);
    assert(!lifted[4].avoid_before && lifted[4].avoid_after);
}
} // namespace

int main() {
    headings();
    cascade();
    wrappers();
}
