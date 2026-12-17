#if defined(NDEBUG)
#error "Flow MathML DOM tests require assertions"
#endif
#include "../src/html_flow_input.h"
#include "../src/html_flow_model.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <string>

namespace {
using namespace bookcore::html;
using flow::Model;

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

struct Input {
    Model model;
    Scene scene;

    const flow::MathNode& formula(std::size_t block = 0, std::size_t piece = 0) const {
        const auto& source = model.blocks.at(block).pieces.at(piece);
        assert(source.math && source.base.empty() && source.annotation.empty());
        return *source.math;
    }
    std::string text(const flow::MathNode& formula) const {
        std::string value;
        std::uint32_t previous = 0;
        formula.each_span([&](const flow::Span& span) {
            const auto it = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                         [&](const auto& node) { return node.id == span.node; });
            assert(it != scene.text_nodes.end() && span.begin < span.end && span.end <= it->text.size());
            assert(span.node > previous);
            previous = span.node;
            value.append(it->text, span.begin, span.end - span.begin);
        });
        return value;
    }
};

Input parse(const std::string& body, const std::string& css = "") {
    Host host;
    Input input;
    const auto html = "<!doctype html><html lang='en'><head><style>"
                      "body,p{margin:0;font:20px/1 serif}" + css + "</style></head><body>" + body + "</body></html>";
    detail::with_flow_document(html, "math.xhtml", 480, 360, host, "", "en", {},
        [&](const auto& root, Scene&& scene, const auto&) {
            input.model = flow::read_model(root, scene, host, "math.xhtml", {}, 480, 360);
            input.scene = std::move(scene);
        });
    return input;
}

void semantics() {
    const auto input = parse("<p>A<a href='#proof' id='eq-link'><math xmlns='http://www.w3.org/1998/Math/MathML'"
                             " id='eq' alttext='one half'><semantics id='alt'>\n"
                             "<mfrac id='f'><mn> 1 </mn><!--ok--><mn>2</mn></mfrac>"
                             "<annotation encoding='application/x-tex'>secret</annotation>"
                             "<annotation-xml encoding='application/xhtml+xml'><span>hidden</span></annotation-xml>"
                             "</semantics></math></a>B</p>", "mfrac{color:#123456}");
    assert(input.model.blocks.size() == 1 && input.model.blocks[0].pieces.size() == 3);
    const auto& formula = input.formula(0, 1);
    assert(!formula.display && formula.id == "eq" && formula.alt_text == "one half");
    const auto& semantic = formula.children.at(0);
    assert(semantic.id == "alt" && semantic.role == MathRole::Row && semantic.children.size() == 1);
    const auto& frac = semantic.children[0];
    assert(frac.id == "f" && frac.role == MathRole::Fraction && frac.children.size() == 2);
    const auto& one = frac.children[0].spans.at(0);
    assert(one.begin == 1 && one.end == 2 && one.style.color == 0xff123456 && one.style.size == 20);
    assert(one.style.font && one.style.language == "en");
    assert(input.scene.text_nodes.size() == 4 && input.scene.text_nodes[1].text == " 1 ");
    assert(input.scene.text_nodes[3].text == "B" && input.scene.text_nodes[3].id > one.node + 3);
    assert(input.model.links.size() == 2 && input.model.links.at(one.node).href == "#proof");
    assert(input.text(formula) == "12" && input.model.blocks[0].pieces.back().base[0].node ==
           input.scene.text_nodes.back().id);
}

void structure() {
    const auto input = parse("<math display='block' id='eq' mathcolor='#004488'><mrow>"
                             "<msup><mi>x</mi><mn>2</mn></msup><mo>+</mo>"
                             "<msub><mi>a</mi><mi>k</mi></msub><mo>=</mo>"
                             "<msubsup><mi>y</mi><mn>1</mn><mn>3</mn></msubsup>"
                             "<mroot><mn>8</mn><mn>3</mn></mroot><msqrt><mn>2</mn><mi>π</mi></msqrt>"
                             "<mtext lang='fr' mathsize='14px'>a <!--split-->b</mtext>"
                             "</mrow></math>", "msup>mn{font-size:10px;color:red}");
    const auto& root = input.formula();
    assert(root.display && root.role == MathRole::Formula && root.id == "eq");
    assert(input.model.blocks[0].align == flow::Alignment::Center && !input.model.blocks[0].justify);
    assert(input.text(root) == "x2+ak=y13832πa b");
    const auto& parts = root.children.at(0).children;
    assert(parts[0].role == MathRole::Superscript && parts[1].role == MathRole::Operator);
    assert(parts[2].role == MathRole::Subscript && parts[4].role == MathRole::SubSup);
    assert(parts[5].role == MathRole::Root && parts[6].role == MathRole::SquareRoot);
    assert(parts[0].children.at(0).style.color == 0xff004488);
    const auto& two = parts[0].children[1].style;
    assert(two.color == 0xffff0000 && two.size == 10);
    assert(parts[7].style.size == 14 && parts[7].style.language == "fr" && parts[7].spans.size() == 2);

    const auto matrix = parse("<p><math><mtable><mtr><mtd><mi>a</mi></mtd><mtd><mi>b</mi></mtd></mtr>"
                              "<mtr><mtd><mi>c</mi></mtd><mtd><mi>d</mi></mtd></mtr></mtable></math></p>");
    const auto& table = matrix.formula().children.at(0);
    assert(table.role == MathRole::Matrix && table.children.size() == 2 && matrix.text(table) == "abcd");
    assert(table.children[0].role == MathRole::MatrixRow && table.children[1].children.size() == 2);
    assert(table.children[1].children[1].role == MathRole::MatrixCell);
}

void display_math() {
    const auto split = parse("<p id='before'>one<math display='block'><mi>x</mi></math>two</p>",
                             "p{text-indent:1em;margin:10px 0 20px;break-after:page}");
    const auto& blocks = split.model.blocks;
    assert(blocks.size() == 3 && blocks[0].id == "before" && blocks[0].indent == 20);
    assert(blocks[0].before == 10 && !blocks[0].force_after && blocks[0].after == 0);
    assert(split.formula(1).display && blocks[1].align == flow::Alignment::Center && !blocks[1].indent);
    assert(blocks[2].after == 20 && blocks[2].force_after && !blocks[2].indent);
    const auto direct = parse("<p id='outer'><math id='inner' display='block'><mi>x</mi></math></p>",
                              "p{margin:10px 0 20px}");
    const auto& box = direct.model.blocks.front();
    assert(direct.model.blocks.size() == 1 && box.before == 10 && box.after == 20);
    assert(box.id.empty() && direct.formula().id == "inner" && box.opening_ids.at(0) == "outer");
    const auto inline_css = parse("<p>A<math display='block'><mi>x</mi></math>B</p>", "math{display:inline}");
    assert(inline_css.model.blocks.size() == 1 && !inline_css.formula(0, 1).display);
}

void reject(const std::string& body, const std::string& css = "") {
    try { parse(body, css); }
    catch (const std::invalid_argument&) { return; }
    catch (const std::length_error&) { return; }
    assert(false);
}

void invalid() {
    for (const auto* body : {"<mfrac><mn>2</mn></mfrac>", "<mtext/>", "<mn><mi>a</mi></mn>",
                             "<msubsup><mi>a</mi><mn>4</mn></msubsup>", "<mi mathvariant='fraktur'>a</mi>",
                             "<mfrac linethickness='0'><mi>a</mi><mn>2</mn></mfrac>",
                             "<semantics><annotation>source</annotation></semantics>", "<mover><mi>x</mi></mover>",
                             "<mtd><mi>x</mi></mtd>", "<mrow>bare</mrow>", "<mtable><mi>x</mi></mtable>",
                             "<mtable><mtr><mtd><mn>1</mn></mtd><mtd><mi>x</mi></mtd></mtr>"
                             "<mtr><mtd><mn>2</mn></mtd></mtr></mtable>"})
        reject(std::string("<math>") + body + "</math>");
    const std::string formula = "<math><mi>x</mi></math>";
    // Vertical MathML is supported upright in vertical-rl and vertical-lr body text.
    {
        const auto v = parse(formula, "body{writing-mode:vertical-rl}");
        assert(v.model.axes.mode == bookcore::WritingMode::VerticalRl && v.model.blocks.size() == 1 &&
               v.model.blocks.front().pieces.size() == 1 && v.model.blocks.front().pieces.front().math);
    }
    reject("<table><tr><td>" + formula + "</td></tr></table>");
    reject("<aside role='doc-footnote' id='note'>" + formula + "</aside>");
    reject("<math><mi id='note'>x</mi></math><aside role='doc-footnote' id='note'>note</aside>");
    reject("<p><ruby>山<rt>" + formula + "</rt></ruby></p>");
    reject("<p><span style='float:left'>" + formula + "</span></p>");
    std::string deep = "<mi>x</mi>";
    for (int i = 0; i < 64; ++i) deep = "<mrow>" + deep + "</mrow>";
    reject("<math>" + deep + "</math>");
    std::string row;
    for (int i = 0; i < 65; ++i) row += "<mtd><mn>1</mn></mtd>";
    reject("<math><mtable><mtr>" + row + "</mtr></mtable></math>");
    reject("<math><mtext>" + std::string(16385, 'X') + "</mtext></math>");
}

} // namespace

int main() {
    semantics();
    structure();
    display_math();
    invalid();
}
