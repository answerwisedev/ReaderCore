#if defined(NDEBUG)
#error "Math flow tests need assertions"
#endif
#include "book/core/html_flow.h"
#include "book/core/html_math.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace {
using namespace bookcore::html;

struct Host final : Platform {
    std::uint32_t next = 0;
    mutable int remaining = -1;
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++next, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string&, std::uint32_t) override { return 0; }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0,0,20,20}; }
    void check_cancelled() const override {
        if (remaining == 0) throw std::runtime_error("cancel math");
        if (remaining > 0) --remaining;
    }
};

const std::string css =
    "<html lang='en'><style>body,p,math{margin:0;padding:0}body{font:24px/1.4 serif}"
    "p{orphans:1;widows:1}</style><body>";
const std::string fraction =
    "<math id='ratio' alttext='seven twelfths'><semantics><mfrac id='bar'><mn>7</mn>"
    "<mn id='den'>12</mn></mfrac><annotation encoding='application/x-tex'>alternate</annotation>"
    "</semantics></math>";
const std::string scripts =
    "<math display='block'><msubsup><mi>x</mi><mn>3</mn><mn>4</mn></msubsup></math>";
const std::string root =
    "<math display='block' id='cube'><mroot><mn>125</mn><mn>3</mn></mroot></math>";

std::string matrix(unsigned rows) {
    std::string s = "<math display='block' id='M'><msqrt><mo>(</mo><mtable>";
    for (unsigned i = 0; i < rows; ++i) {
        s += "<mtr><mtd><mn>" + std::to_string(2*i) + "</mn></mtd><mtd><mn>" +
             std::to_string(2*i+1) + "</mn></mtd></mtr>";
    }
    return s + "</mtable><mo>)</mo></msqrt></math>";
}

struct Sample {
    FlowFontResolver fonts;
    bool native;
    ParagraphStrategy strategy;

    FlowCursor start(Host& host, const std::string& body, float w, float h,
                     std::size_t columns = 1, bool continuous = false) const {
        FlowOptions options;
        options.paragraph = strategy;
        options.continuous = continuous;
        if (columns > 1)
            options.columns = FlowColumns{.count = columns, .gap = 10, .fill = ColumnFill::BalanceAll};
        return FlowCursor(css + body + "</body></html>", "math.xhtml", w, h, host, fonts, options);
    }

    Scene render(const std::string& body, float w = 320, float h = 480,
                 std::size_t count = 1, bool continuous = false) const {
        Host host;
        auto cursor = start(host, body, w, h, count, continuous);
        std::vector<std::vector<std::uint8_t>> checkpoints;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= 20);
            if (!cursor.done()) checkpoints.push_back(cursor.checkpoint("math"));
        }
        const auto bytes = serialize_scene(cursor.scene());
        for (const auto& checkpoint : checkpoints) {
            Host fresh;
            auto cold = start(fresh, body, w, h, count);
            cold.restore(checkpoint, "math");
            assert(cold.checkpoint("math") == checkpoint);
            assert(serialize_scene(cold.finish()) == bytes);
        }
        auto scene = deserialize_scene(bytes);
        assert(scene.warnings.empty() && serialize_scene(scene) == bytes);
        for (const auto& expr : scene.math) {
            assert(expr.math_font == native && expr.scale > 0 && expr.scale <= 1);
            const auto& b = expr.nodes[0].bounds;
            assert(b.x >= 0 && b.y >= 0 && b.x + b.width <= scene.width && b.y + b.height <= scene.height);
        }
        return scene;
    }
};

void navigation(const Sample& sample) {
    const auto scene = sample.render("<p>Read " + fraction + " aloud.</p>" + scripts + root);
    assert(scene.math.size() == 3);
    const auto& expr = scene.math.front();
    assert(expr.alt_text == "seven twelfths" && expr.nodes.size() == 5 && expr.scale == 1);
    SceneTextIndex text(scene);
    assert(text.find_text("alternate").empty());
    MathNavigator nav(scene, 0);
    const auto nodes = nav.visits();
    const auto& num = nodes[3];
    const auto& den = nodes[4];
    assert(num.operand == MathOperand::Numerator && den.operand == MathOperand::Denominator);
    assert(nodes[2].first_child == 4 && num.parent == 3 && den.previous_sibling == 4);
    assert(!num.previous_sibling && num.next_sibling == 5 && !den.next_sibling);
    assert(text.selected_text(num.source.start, num.source.end) == "7");
    assert(text.selected_text(den.source.start, den.source.end) == "12");
    assert(text.selected_text(nodes[0].source.start, nodes[0].source.end) == "712");
    assert(nav.locate(den.source.start) == 5 && !nav.locate(den.source.end));
    const auto& bar = scene.commands.at(expr.nodes[2].command_begin);
    assert(bar.kind == CommandKind::Fill && bar.box.height > 0);
    const auto hit = [&](const Box& b) { return nav.hit_test(b.x + b.width / 2, b.y + b.height / 2); };
    assert(hit(bar.box) == 3 && hit(num.bounds) == 4 && hit(den.bounds) == 5);
    assert(!nav.hit_test(-1, -1));
    auto window = project_scene_window(scene, bar.box.y, bar.box.y + bar.box.height);
    assert(window.math.size() == 1 && MathNavigator(window, 0).visits()[4].source == den.source);
    const auto& before = scene.commands.front();
    assert(before.text == "Read" && before.text_baseline == expr.nodes.front().baseline);

    const MathNavigator powers(scene, 1), cube(scene, 2);
    const auto p = powers.visits();
    assert(p[2].operand == MathOperand::Base && p[3].operand == MathOperand::Subscript &&
           p[4].operand == MathOperand::Superscript);
    assert(p[4].bounds.y + p[4].bounds.height < p[3].bounds.y);
    const auto& r = scene.math.back();
    const auto& sign = scene.commands[r.nodes.front().command_begin];
    assert(!sign.text_node && sign.text == "√");
    const auto v = cube.visits();
    assert(v[2].operand == MathOperand::Radicand && v[3].operand == MathOperand::Degree);
    assert(v[3].bounds.x < v[2].bounds.x && v[3].bounds.y < v[2].bounds.y);
    assert(text.selected_text(v[0].source.start, v[0].source.end) == "1253");
    assert(cube.hit_test(sign.box.x, sign.box.y) == 2);
    for (const auto& node : r.nodes) if (!node.id.empty()) {
        const auto a = std::ranges::find(scene.anchors, node.id, &ElementAnchor::id);
        assert(a != scene.anchors.end() && a->bounds == node.bounds);
    }
}

void stretching(const Sample& sample) {
    const auto scene = sample.render(matrix(8), 210, 700);
    assert(scene.math.size() == 1 && scene.math[0].scale == 1);
    const MathNavigator nav(scene, 0);
    const SceneTextIndex text(scene);
    unsigned cells = 0, fences = 0;
    for (const auto& v : nav.visits()) {
        if (v.operand == MathOperand::MatrixCell) {
            assert(v.row == cells / 2 + 1 && v.column == cells % 2 + 1);
            assert(text.selected_text(v.source.start, v.source.end) == std::to_string(cells));
            ++cells;
        }
        if (v.role == MathRole::Operator) {
            const auto& b = v.bounds;
            auto h = text.hit_test(b.x + b.width / 2, b.y + b.height / 2, 0);
            assert(h && h->cluster_begin == v.source.start && h->cluster_end == v.source.end);
            const auto boxes = text.selection_geometry(v.source.start, v.source.end);
            assert(boxes.size() == 1 && !boxes.front().vertical);
            assert(std::abs(boxes.front().bounds.width - b.width) < .001f);
            ++fences;
        }
    }
    assert(cells == 16 && fences == 2);
    unsigned count = 0;
    for (const auto& c : scene.commands) {
        if (c.text != "(" && c.text != ")" && c.text != "√") continue;
        ++count;
        if (sample.native) {
            assert(c.text_axis == TextAxis::Horizontal && c.shaped_text->runs.front().glyphs.size() > 1);
        } else {
            assert(c.text_axis == TextAxis::MathStretch && c.text_scale_x < 1);
        }
    }
    assert(count == 3);
    const auto small = sample.render(matrix(8), 210, 132);
    assert(small.math[0].scale < 1 && small.math[0].nodes.size() == scene.math[0].nodes.size());
    const auto scroll = sample.render(matrix(8), 210, 132, 1, true);
    assert(scroll.math[0].scale == 1 && scroll.height > 132);
}

void anchors_and_operators(const Sample& sample) {
    const auto scene = sample.render("<p id='marker'></p><p id='wrapper'>" + root +
                                     "</p><p style='break-before:page'>Tail</p>", 280, 240);
    assert(scene.math.size() == 1);
    for (const auto* id : {"marker", "wrapper", "cube"}) {
        const auto a = std::ranges::find(scene.anchors, id, &ElementAnchor::id);
        assert(a != scene.anchors.end() && a->bounds.y < 240);
    }
    const auto m = [&](const std::string& content) {
        return sample.render("<math display='block'>" + content + "</math>");
    };
    const auto adjacent = m("<mi>x</mi><mi>f</mi>");
    const auto product = m("<mi>x</mi><mo>&#x2062;</mo><mi>f</mi>");
    const auto& nodes = product.math.front().nodes;
    assert(nodes.front().bounds.width == adjacent.math.front().nodes.front().bounds.width);
    assert(nodes[2].bounds.width == 0);
    const auto position = MathNavigator(product, 0).visits()[2].source;
    assert(SceneTextIndex(product).selected_text(position.start, position.end) == "\u2062");
    assert(SceneTextIndex(product).selection_geometry(position.start, position.end).empty());
    const auto negative = m("<mo>(</mo><mo>−</mo><mn>2</mn><mo>)</mo>");
    const auto& op = negative.math.front().nodes;
    assert(std::abs(op[2].bounds.x + op[2].bounds.width - op[3].bounds.x) < .001f);
}

void links_and_whitespace(const Sample& sample) {
    const auto linked = sample.render(
        "<p>See <a id='goto' href='#proof'><math><msqrt><mfrac><mn>4</mn><mn>9</mn>"
        "</mfrac></msqrt></math></a>.</p><p id='proof' style='break-before:page'>Proof</p>");
    assert(linked.links.size() == 1 && linked.links.front().href == "#proof");
    const auto& bounds = linked.math.front().nodes.front().bounds;
    assert(linked.links.front().bounds == bounds);
    const auto link = std::ranges::find(linked.anchors, "goto", &ElementAnchor::id);
    assert(link != linked.anchors.end() && link->bounds == bounds);

    const auto label = [&](const std::string& text) {
        return sample.render("<math><mtext>" + text + "</mtext></math>");
    };
    const auto plain = label("if x");
    for (const auto* original : {"if\n    x", "if\tx", "if   x"}) {
        const auto formatted = label(original);
        const auto& c = formatted.commands.front();
        assert(c.box == plain.commands.front().box);
        assert(c.text == original && c.shaped_text);
        const auto& glyphs = c.shaped_text->runs.front().glyphs;
        const auto space = std::ranges::find(glyphs, 2, &PositionedGlyph::source_begin);
        assert(space != glyphs.end() && space->source_end == c.text.size() - 1);
        const auto range = MathNavigator(formatted, 0).visits().front().source;
        assert(SceneTextIndex(formatted).selected_text(range.start, range.end) == original);
    }
}

void missing_radical(const Sample& sample) {
    auto scene = sample.render("<p>1</p>" + root +
        "<math><msqrt><mfrac><mn>1</mn><mn>2</mn></mfrac></msqrt></math>"
        "<p style='break-before:page'>2</p>");
    assert(scene.math.size() == 2);
    for (const auto& formula : scene.math) {
        const auto& c = scene.commands.at(formula.nodes.front().command_begin);
        assert(c.kind == CommandKind::FillPath && !c.text_node && c.text.empty());
        assert(!c.path.empty() && c.path.back() == 3);
        const auto window = project_scene_window(scene, c.box.y, c.box.y + c.box.height);
        assert(window.math.size() == 1);
    }
    const auto range = MathNavigator(scene, 0).visits().front().source;
    assert(SceneTextIndex(scene).selected_text(range.start, range.end) == "1253");
    auto& sign = scene.commands.at(scene.math.front().nodes.front().command_begin);
    sign.path[1] = sign.box.x - sign.box.width;
    bool rejected = false;
    try { (void)serialize_scene(scene); } catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
}

void pagination(const Sample& sample) {
    const auto long_ratio = "<math display='block'><mfrac><mn>12345678901234567890</mn>"
                            "<mfrac><mn>24</mn><mn>11</mn></mfrac></mfrac></math>";
    const auto body = "<p>First " + fraction + " last.</p>" + long_ratio + root + scripts +
                      "<p>Start " + fraction + " finish.</p>" + matrix(4);
    const auto narrow = sample.render(body, 294, 156, 2);
    assert(narrow.math.size() == 6 && narrow.fragmentation_breaks.size() > 2);
    assert(narrow.math[0].scale == 1 && narrow.math[1].scale < 1);
    for (const auto& expr : narrow.math) {
        const auto& root = expr.nodes.front();
        const auto track = std::ranges::find_if(narrow.flow_fragments, [&](const auto& f) {
            return f.command_begin <= root.command_begin && root.command_end <= f.command_end;
        });
        assert(track != narrow.flow_fragments.end() && root.bounds.width <= track->bounds.width);
    }
    const auto wide = sample.render(body, 700, 960);
    assert(wide.math.size() == narrow.math.size() && wide.math[1].scale == 1);
    const auto wide_source = MathNavigator(wide, 1).visits().front().source;
    const auto target = MathNavigator(narrow, 1).visits().front().source;
    assert(wide_source == target);
    const auto quote = SceneTextIndex(wide).capture_selector(wide_source);
    assert(quote);
    const auto found = SceneTextIndex(narrow).resolve_selector(*quote);
    assert(found && found->range == target);
    Host host;
    auto retry = sample.start(host, body, 294, 156, 2);
    assert(retry.next() && !retry.done());
    const auto prefix = serialize_scene(retry.scene());
    host.remaining = 2;
    try { retry.next(); assert(false); }
    catch (const std::runtime_error& e) { assert(std::string(e.what()) == "cancel math"); }
    assert(serialize_scene(retry.scene()) == prefix);
    host.remaining = -1;
    assert(serialize_scene(retry.finish()) == serialize_scene(narrow));
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 4);
    bookcore::text::TextEngine engine;
    for (int i = 1; i < argc; ++i) {
        std::ifstream file(argv[i], std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
        auto face = engine.load_font(bytes);
        for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
            const Sample sample{[&](std::uint32_t) {
                return FlowFonts{{face}, {GlyphFont{"face", 0, 400, false, {}}}};
            }, i == 1, strategy};
            if (i == 3) {
                assert(!face.has_glyph(U'√'));
                missing_radical(sample);
                continue;
            }
            if (!face.has_glyph(U'⟨')) {
                const auto fenced = sample.render("<math><mo>⟨</mo><mfrac><mn>1</mn><mn>2</mn>"
                                                  "</mfrac><mo>⟩</mo></math>");
                const auto range = MathNavigator(fenced, 0).visits().front().source;
                assert(SceneTextIndex(fenced).selected_text(range.start, range.end) == "⟨12⟩");
                assert(fenced.commands.front().shaped_text->runs.front().glyphs.front().id == 0);
            }
            navigation(sample);
            anchors_and_operators(sample);
            links_and_whitespace(sample);
            stretching(sample);
            pagination(sample);
        }
    }
}
