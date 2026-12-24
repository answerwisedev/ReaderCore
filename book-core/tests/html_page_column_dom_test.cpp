#if defined(NDEBUG)
#error "Column tests require assertions"
#endif
#include "../src/html_page_input.h"
#include "../src/html_page_model.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <limits>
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

std::string source(const std::string& css, const std::string& body) {
    return "<!doctype html><html><head><style>"
           "html,body,p,h2,table,figure{margin:0;padding:0;font:16px/20px serif}" +
           css + "</style></head><body>" + body + "</body></html>";
}

bool expect_plain = false;  // the element is shown plainly, with a diagnostic
bool expect_single = false;  // its columns are shown as one, with a diagnostic

Model parse(const std::string& css, const std::string& body = "<p>A</p>",
            const PageOptions& options = {}, const std::string& reader = "") {
    Host host;
    Model result;
    detail::with_styled_document(source(css, body), "columns.xhtml", 480, 360, host, reader, "en", {},
        [&](const auto& root, Scene&& scene, const auto&) {
            result = typeset::read_model(root, scene, host, "columns.xhtml", options, 480, 360, detail::PageSetup{});
            assert(expect_plain == std::ranges::any_of(scene.warnings, [](const auto& w) {
                return w.find("shown as plain content") != std::string::npos; }));
            assert(expect_plain || expect_single != scene.warnings.empty());
        });
    return result;
}

template<class Fn> void rejects(Fn fn) {
    try { fn(); }
    catch (const std::invalid_argument&) { return; }
    assert(false);
}

void geometry() {
    const auto result = parse("body{padding:0 20px;column-count:2;column-gap:10%;"
                              "column-rule:2px solid #123456}p{text-indent:50%}"
                              "table,img{width:50%}",
                              "<p>A</p><img src='pic'/><table><tr><td>B</td></tr></table>");
    const auto& a = result.axes;
    assert(a.full_inline_size() == 440 && a.columns == 2 && a.column_gap == 44);
    assert(a.inline_size() == 198 && a.column_fill == ColumnFill::Balance && !a.reverse_columns);
    assert(a.column_rule.size == 2 && a.column_rule.color == 0xff123456);
    assert(result.blocks.size() == 3 && result.blocks[0].indent == 99);
    assert(result.blocks[1].figure && result.blocks[1].figure->images.size() == 1
           && result.blocks[1].figure->images.front().width == 99);
    assert(result.blocks[2].table && result.blocks[2].table->width == 99);

    const auto root = parse("html{columns:3;gap:6px 12px;column-fill:balance-all;direction:rtl}");
    assert(root.axes.columns == 3 && root.axes.inline_size() == 152 && root.axes.column_gap == 12);
    assert(root.axes.column_fill == ColumnFill::BalanceAll && root.axes.reverse_columns);
    assert(root.axes.offset() == 328 && root.blocks[0].rtl);
    for (const std::string mode : {"vertical-rl", "vertical-lr"}) {
        auto vertical = parse("body{writing-mode:" + mode + ";columns:2;column-gap:10%}").axes;
        assert(vertical.vertical() && vertical.inline_size() == 162 && vertical.block_size() == 480);
        assert(vertical.column_gap == 36 && !vertical.reverse_columns);
        vertical.column = 1;
        const auto start = vertical.map(0, 0, 8, 20, 0);
        assert(start.y == 198 && start.x == (mode == "vertical-rl" ? 460 : 0));
    }
    assert(parse("body{columns:3}").axes.column_gap == 16);
    assert(parse("body{columns:3;column-gap:1.5em}").axes.column_gap == 24);
    assert(parse("body{column-width:140px;column-gap:20px}").axes.columns == 3);
    assert(parse("body{columns:4 160px;column-gap:0}").axes.columns == 3);
    assert(parse("body{columns:160px 2;column-gap:0}").axes.columns == 2);
    assert(parse("body{columns:auto 500px}").axes.columns == 1);
    assert(parse("body{columns:3;column-gap:240px}").axes.columns == 2);
    assert(parse("body{columns:1px;column-gap:0}").axes.columns == 64);
    assert(parse("body{column-count:999;column-gap:0}").axes.columns == 64);
    assert(parse("body{columns:7.5px;gap:0}").axes.columns == 64);
    assert(parse("body{columns:7.6px;gap:0}").axes.columns == 63);
    assert(parse("body{columns:7.4px;gap:0}").axes.columns == 64);
}

void cascade() {
    const auto a = parse("body{--tracks:100px 4;--spaces:1px 3px;--fill:auto;"
                         "columns:var(--tracks);column-count:2;gap:var(--spaces);"
                         "column-fill:var(--fill)}").axes;
    assert(a.columns == 2 && a.column_gap == 3 && a.column_fill == ColumnFill::Auto);
    const auto b = parse("body{column-count:3!important;columns:2;column-gap:8px!important;"
                         "gap:4px 24px;column-fill:auto}", "<p>X</p>", {},
                         "body{column-fill:balance-all}").axes;
    assert(b.columns == 3 && b.column_gap == 8 && b.column_fill == ColumnFill::BalanceAll);
    const auto c = parse("body{columns:2;columns:4 3;columns:8px -2em;column-gap:10px;gap:-3px 20px}").axes;
    assert(c.columns == 2 && c.column_gap == 10);
    assert(parse("body{column-width:300px;columns:2 auto}").axes.columns == 2);
    assert(parse("html{columns:3}body{columns:auto}").axes.columns == 1);
    assert(parse("html{columns:3}body{column-count:2}").axes.columns == 2);
    assert(parse("body{-webkit-columns:2;-moz-column-gap:10px}").axes.column_gap == 10);
    assert(parse("body{columns:2;column-gap:0;gap:initial}").axes.column_gap == 16);
    assert(parse("html{columns:2;column-fill:auto}body{columns:inherit;column-fill:inherit}")
               .axes.column_fill == ColumnFill::Auto);
}

void overrides() {
    const std::string css = "body{columns:2 210px;gap:12px;column-fill:auto}";
    PageOptions options;
    auto& tracks = options.columns.emplace();
    tracks.count = 3;
    const auto count = parse(css, "<p>X</p>", options).axes;
    assert(count.columns == 3 && count.column_gap == 12 && count.column_fill == ColumnFill::Auto);
    tracks.count = 0;
    tracks.width = 120;
    tracks.gap = 0;
    tracks.fill = ColumnFill::BalanceAll;
    const auto width = parse(css, "<p>X</p>", options).axes;
    assert(width.columns == 4 && width.inline_size() == 120 && width.column_fill == ColumnFill::BalanceAll);
    tracks.width = 0;
    assert(parse(css, "<p>X</p>", options).axes.columns == 1);
    tracks.count = 65;
    rejects([&] { parse(css, "<p>X</p>", options); });
    tracks.count = 2;
    for (const auto bad : {-1.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        tracks.width = bad;
        rejects([&] { parse(css, "<p>X</p>", options); });
        tracks.width = 0;
        tracks.gap = bad;
        rejects([&] { parse(css, "<p>X</p>", options); });
        tracks.gap.reset();
    }
    options.continuous = true;
    const auto scroll = parse(css + "p{break-before:column;break-inside:avoid-column;text-indent:10%}",
                              "<p>X</p>", options);
    assert(scroll.axes.columns == 1 && scroll.axes.inline_size() == 480 && scroll.axes.column_gap == 0);
    assert(scroll.blocks[0].indent == 48 && !scroll.blocks[0].column_before && !scroll.blocks[0].avoid_inside);
    // A plain nested multi-column element is laid out since M3 B (one
    // table cell, with its background, borders and padding).
    const auto local = parse("p{column-count:2}");
    assert(local.blocks.size() == 1 && local.blocks[0].table && local.axes.columns == 1);
    assert(local.blocks[0].table->rows[0].cells[0].content.columns == 2);
    const auto decorated = parse("p{column-count:2;height:90px;background-image:linear-gradient(red,blue)}");
    assert(decorated.blocks[0].table->rows[0].cells[0].content.columns == 2);
    assert(decorated.blocks[0].table->rows[0].cells[0].height == 90);
    // Columns inside columns are one column.
    expect_single = true;
    const auto inner = parse("body{columns:2}div{column-width:90px}", "<div>X</div>");
    assert(inner.blocks.size() == 1 && !inner.blocks[0].table && inner.axes.columns == 2);
    expect_single = false;
}

void breaks() {
    const auto blocks = parse("body{columns:3}p{break-after:column;break-before:avoid-column;"
                              "break-inside:avoid-column}h2{break-before:column;break-after:page}",
                              "<p>A</p><h2>B</h2><p style='break-after:column;break-after:left'>C</p>").blocks;
    assert(blocks[0].column_after && blocks[0].avoid_before && blocks[0].avoid_inside && !blocks[0].force_after);
    assert(blocks[1].column_before && !blocks[1].force_before && blocks[1].force_after && !blocks[1].column_after);
    assert(!blocks[2].column_after && blocks[2].force_after == FragmentationPageSide::Left);
    const auto single = parse("p{break-before:column;break-after:avoid-column}").blocks;
    assert(!single.front().column_before && !single.front().force_before && !single.front().avoid_after);

    const auto split = parse("body{columns:2}p,table{break-before:column;break-after:column}"
                             "img{float:left}tbody{break-before:column;break-after:column}"
                             "tr:last-child{break-before:column;break-after:right}",
                             "<p><img src='a'/>Text</p><table><caption>Grid</caption>"
                             "<tbody><tr><td>A</td></tr><tr><td>B</td></tr></tbody></table>").blocks;
    assert(split.size() == 4 && split[0].figure && split[0].column_before && !split[0].column_after);
    assert(!split[1].column_before && split[1].column_after);
    assert(split[2].column_before && !split[3].column_before && split[3].column_after);
    const auto& rows = split[3].table->rows;
    assert(rows.size() == 2 && rows[0].column_before && !rows[0].column_after && rows[1].column_before);
    assert(!rows[1].column_after && rows[1].force_after == FragmentationPageSide::Right);
}

} // namespace

int main() {
    geometry();
    cascade();
    overrides();
    breaks();
}
