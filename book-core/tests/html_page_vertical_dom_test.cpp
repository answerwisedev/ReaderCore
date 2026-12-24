#if defined(NDEBUG)
#error "Vertical DOM tests require assertions"
#endif
#include "../src/html_page_input.h"
#include "../src/html_page_model.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>
#include <string>

namespace {
using namespace bookcore::html;
using typeset::Model;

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

    const std::vector<typeset::Source>& pieces() const {
        assert(model.blocks.size() == 1);
        return model.blocks.front().pieces;
    }
    std::string source(const std::vector<typeset::Span>& spans, bool cells_only = false) const {
        std::string value;
        for (const auto& span : spans) {
            const auto it = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                         [&](const auto& n) { return n.id == span.node; });
            assert(it != scene.text_nodes.end() && span.begin < span.end && span.end <= it->text.size());
            if (cells_only && !span.combine) continue;
            if (cells_only) value += '[';
            value.append(it->text, span.begin, span.end - span.begin);
            if (cells_only) value += ']';
        }
        return value;
    }
    std::string cells() const {
        std::string value;
        for (const auto& p : pieces()) value += source(p.base, true);
        return value;
    }
};

Input parse(const std::string& content, const std::string& css = "", const PageOptions& options = {}) {
    Host host;
    Input result;
    const auto html = "<!doctype html><html><head><style>body{writing-mode:vertical-rl}" +
                      css + "</style></head><body><p>" + content + "</p></body></html>";
    detail::with_styled_document(html, "vertical.xhtml", 480, 360, host, "", "ja", {},
        [&](const auto& root, Scene&& scene, const auto&) {
            result.model = typeset::read_model(root, scene, host, "vertical.xhtml", options, 480, 360, detail::PageSetup{});
            assert(scene.warnings.empty());
            result.scene = std::move(scene);
        });
    return result;
}

void numbers() {
    const std::string input = "2026年2月23日００３/123/4\u0301/5\ufe0f\u20e3";
    const auto dates = parse(input, "html{text-combine-upright:digits}");
    assert(dates.cells() == "[2][23]");
    assert(dates.source(dates.pieces().front().base) == input);
    const auto& spans = dates.pieces().front().base;
    assert(spans.size() == 5 && spans.front().begin == 0 && spans.back().end == input.size());
    for (std::size_t i = 1; i < spans.size(); ++i)
        assert(spans[i].begin == spans[i-1].end && spans[i].node == spans[0].node);
    assert(parse(input, "p{text-combine-upright:digits 3}").cells() == "[2][23][123]");
    assert(parse(input, "body{--d:digits 4}p{text-combine-upright:var(--d)}").cells() == "[2026][2][23][123]");
    for (const auto* invalid : {"digits 1", "digits 2.5", "digits 5", "digits -2", "digits 2 3", "horizontal"})
        assert(parse("12", std::string("p{text-combine-upright:") + invalid + "}").cells().empty());
    assert(parse("123", "p{text-combine-upright:all;text-combine-upright:digits 5}").cells() == "[123]");
    PageOptions direction;
    direction.writing_mode = bookcore::WritingMode::HorizontalTb;
    assert(parse("12", "p{text-combine-upright:all}", direction).cells().empty());
    direction.writing_mode = bookcore::WritingMode::VerticalLr;
    assert(parse("12", "body{writing-mode:horizontal-tb}p{text-combine-upright:all}", direction).cells() == "[12]");
}

void inline_boxes() {
    const auto all = parse(" \t a  b  ", "p{-webkit-text-combine:horizontal}");
    assert(all.cells() == "[a  b]" && all.source(all.pieces().front().base) == " \t a  b  ");
    assert(parse("12", "p{-epub-text-combine:horizontal!important;text-combine-upright:none}").cells() == "[12]");
    assert(parse("12", "p{-webkit-text-combine:horizontal;text-combine-upright:none}").cells().empty());
    const auto legacy = "body{--old:horizontal}p{-webkit-text-combine:var(--old)!important;"
                        "text-combine-upright:none}";
    assert(parse("12", legacy).cells() == "[12]");
    assert(parse("12", "body{--old:horizontal}p{text-combine-upright:var(--old)}").cells().empty());
    const auto css = "span{-epub-text-combine-upright:digits 4}";
    assert(parse("12<span><b>34</b></span>", css).cells() == "[34]");
    assert(parse("12<span><b></b>34</span>", css).cells() == "[34]");
    assert(parse("<span>12<b>34</b></span>", css).cells().empty());
    assert(parse("<span>12345<b>6</b>7</span>", css).cells().empty());
    assert(parse("<span>12</span><span>34</span>", css).cells() == "[12][34]");
    assert(parse("<span>12<b>34</b></span>", "span{text-combine-upright:all}").cells().empty());
    assert(parse("<span>12 <b> 34</b></span>", "span{text-combine-upright:all}").cells().empty());
    const auto resets = parse("1月<span>2</span>日<b>3</b>分<i>4</i>秒<em>5</em>",
                              "html{text-combine-upright:digits;text-spacing-trim:space-all}"
                              "span{text-combine-upright:none;text-spacing-trim:normal}"
                              "b{text-combine-upright:inherit}i{text-combine-upright:initial}"
                              "em{text-combine-upright:unset;text-spacing-trim:initial}");
    assert(resets.cells() == "[1][3][5]");
    const auto& spans = resets.pieces().front().base;
    assert(spans.front().style.space_all && !spans[2].style.space_all && !spans.back().style.space_all);
}

void spacing() {
    const auto parsed = parse("甲<span>乙<b>丙</b></span><i>丁</i><em>戊</em><strong>己</strong>",
                              "html{--spacing:space-all;text-spacing-trim:var(--spacing)}"
                              "body{writing-mode:vertical-lr}p{text-spacing-trim:inherit}"
                              "span{text-spacing-trim:normal;text-spacing-trim:unsupported}"
                              "i{text-spacing-trim:unset}em{text-spacing-trim:initial}"
                              "strong{text-spacing-trim:unsupported}");
    const auto& spans = parsed.pieces().front().base;
    assert(spans.size() == 6 && spans[0].style.space_all && !spans[1].style.space_all);
    assert(!spans[2].style.space_all && spans[3].style.space_all);
    assert(!spans[4].style.space_all && spans[5].style.space_all);
    const auto invalid = parse("字", "p{text-spacing-trim:space-all normal}");
    assert(!invalid.pieces()[0].base.front().style.space_all);
}

void isolates() {
    const auto css = "bdi{text-combine-upright:all}";
    const auto wrapped = parse("日<bdi>12</bdi>月", css);
    const auto& pieces = wrapped.pieces();
    assert(pieces.size() == 5 && pieces[1].control == "\u2066" && pieces[3].control == "\u2069");
    assert(wrapped.source(pieces[2].base, true) == "[12]" && wrapped.scene.text_nodes.size() == 3);
    const auto automatic = parse("日<bdi dir='auto'>12</bdi>月", css);
    assert(automatic.pieces()[1].control == "\u2068" && automatic.cells() == "[12]");
    const auto ruby = parse("<ruby>月<rt><bdi>12</bdi></rt></ruby>", css);
    assert(ruby.pieces().size() == 1 && ruby.source(ruby.pieces()[0].annotation, true) == "[12]");
    // Vertical bidirectional runs (explicit dir='rtl' and dir='auto' with Hebrew/Arabic) are preserved.
    {
        const auto rtl_bdi = parse("<bdi dir='rtl'>12</bdi>", css);
        assert(rtl_bdi.pieces().size() >= 3 && rtl_bdi.pieces()[0].control == "\u2067");
        const auto heb_bdi = parse("<bdi dir='auto'>אב</bdi>", css);
        assert(heb_bdi.pieces().size() >= 3 && heb_bdi.pieces()[0].control == "\u2068");
    }
}

void ruby_pairs() {
    using typeset::RubyAlign;
    const auto a = parse("<ruby>東<rp>(</rp><rt>とう</rt><rp>)</rp>京<rt>きょう</rt></ruby>",
                         "ruby{ruby-position:under;ruby-align:start}rt{ruby-align:center}");
    const auto& p = a.pieces();
    assert(p.size() == 2 && p[0].ruby && p[1].ruby);
    assert(a.source(p[0].base) == "東" && a.source(p[0].annotation) == "とう");
    assert(a.source(p[1].base) == "京" && a.source(p[1].annotation) == "きょう");
    assert(p[0].ruby_under && p[1].ruby_under && p[0].ruby_align == RubyAlign::Start &&
           p[0].annotation_align == RubyAlign::Center);
    assert(a.scene.text_nodes.size() == 4);
    assert(p[0].annotation.front().node == p[0].base.front().node + 2);
    assert(p[1].base.front().node == p[0].annotation.front().node + 2);

    const auto b = parse("<ruby><rb>12</rb> <rb>月</rb><rt>じゅうに</rt><rt>がつ</rt></ruby>",
                         "ruby{-webkit-ruby-position:after;-epub-ruby-align:space-between}"
                         "rb{text-combine-upright:digits}rt:last-child{ruby-position:initial;ruby-align:initial}");
    const auto& q = b.pieces();
    assert(q.size() == 2 && q[0].ruby_under && !q[1].ruby_under);
    assert(b.cells() == "[12]" && b.source(q[1].base) == "月" && b.source(q[1].annotation) == "がつ");
    assert(q[0].ruby_align == RubyAlign::SpaceBetween && q[0].annotation_align == RubyAlign::SpaceBetween &&
           q[1].annotation_align == RubyAlign::SpaceAround);
    const auto group = parse("<ruby><rb>山</rb><rb>川</rb><rt>やまかわ</rt></ruby>");
    assert(group.pieces().size() == 1 && group.pieces()[0].base.size() == 2);
    assert(group.source(group.pieces()[0].base) == "山川");
    const auto mixed = parse("<ruby>第<b>2</b><rt>だいに</rt>章</ruby>");
    assert(mixed.pieces().size() == 2 && mixed.source(mixed.pieces()[0].base) == "第2");
    assert(!mixed.pieces()[1].ruby && mixed.source(mixed.pieces()[1].base) == "章");
}

// Percentages of a picture's width refer to the box around it, also where
// that is the direction in which the lines follow each other.
void picture_boxes() {
    const auto image = [](const std::string& css, const std::string& body) {
        const auto input = parse(body, "body{margin:0}img{width:100%}" + css);
        for (const auto& block : input.model.blocks) {
            if (block.figure)
                for (const auto& picture : block.figure->images) return picture.height;
            for (const auto& piece : block.pieces)
                if (piece.image) return piece.image->height;
        }
        assert(false);
        return 0.f;
    };
    const std::string box = "</p><div class='b'><img src='p.png'/></div><p>Text";
    const float page = image("", box);
    assert(page > 0);
    const auto half = [&](float value) { return std::abs(value - page / 2) < .01f; };
    assert(half(image(".b{width:50%}", box)));
    assert(half(image(".b{width:50%;float:right}", box)));
    assert(half(image(".b{max-width:50%;float:left}", box)));
    assert(half(image(".b{width:50%;padding:0 10px;box-sizing:border-box;float:right}", box) + 20));
    // Asked to fill both sides, it keeps its proportions unless both are known.
    const auto advance = [](const std::string& css) {
        const auto input = parse("</p><div class='b'><img src='p.png'/></div><p>Text",
                                 "body{margin:0}img{width:100%;height:100%}" + css);
        for (const auto& block : input.model.blocks)
            for (const auto& piece : block.pieces) if (piece.image) return piece.image->width;
        assert(false);
        return 0.f;
    };
    assert(advance("") == -1 && advance(".b{width:80px}") == -1);
    assert(advance(".b{width:80px;height:120px}") == 120);
    assert(half(image(".o{width:50%}", "</p><div class='o'>" + box.substr(4) + "</p></div><p>End")));
}
} // namespace

int main() {
    picture_boxes();
    numbers();
    inline_boxes();
    spacing();
    isolates();
    ruby_pairs();
}
