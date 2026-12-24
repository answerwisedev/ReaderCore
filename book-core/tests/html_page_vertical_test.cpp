#if defined(NDEBUG)
#error "Vertical typography tests require assertions"
#endif

#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;
using Axis = TextAxis;
constexpr auto revision = "field-jp-vertical-v1";
constexpr float em = 16;
bool near(float a, float b) { return std::abs(a - b) < .001f; }
float right(Box b) { return b.x + b.width; }
float bottom(Box b) { return b.y + b.height; }

struct Host final : Platform {
    std::uint32_t id = 0;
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

struct Chapter {
    const FontResolver& fonts;
    ParagraphStrategy strategy;
    WritingMode mode;

    Scene render(const std::string& body, bool columns = false) const {
        const std::string writing = mode == WritingMode::HorizontalTb ? "horizontal-tb" :
            mode == WritingMode::VerticalRl ? "vertical-rl" : "vertical-lr";
        const auto source = "<html lang='ja'><style>html{writing-mode:" + writing + "}"
            "body,p{margin:0;padding:0;font:16px/16px serif;orphans:1;widows:1}"
            "rt{font-size:8px}.cell{text-combine-upright:all}</style><body>" + body + "</body></html>";
        PageOptions options;
        options.paragraph = strategy;
        if (columns) options.columns = ColumnOptions{.count = 2, .gap = 0, .fill = ColumnFill::Auto};
        auto open = [&](Host& host) {
            return PageCursor(source, "vertical.xhtml", columns ? 2 * em : 320, columns ? 8 * em : 320,
                              host, fonts, options);
        };
        Host host;
        auto cursor = open(host);
        assert(cursor.writing_mode() == mode);
        std::vector<std::vector<std::uint8_t>> saved;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= 12);
            if (!cursor.done()) saved.push_back(cursor.checkpoint(revision));
        }
        assert(cursor.done() && cursor.scene().warnings.empty());
        const auto bytes = serialize_scene(cursor.scene());
        for (const auto& state : saved) {
            Host fresh;
            auto resumed = open(fresh);
            resumed.restore(state, revision);
            assert(resumed.checkpoint(revision) == state);
            assert(serialize_scene(resumed.finish()) == bytes);
        }
        auto scene = deserialize_scene(bytes);
        assert(serialize_scene(scene) == bytes);
        return scene;
    }
};

TextRange unique(const SceneTextIndex& index, const std::string& text) {
    const auto hits = index.find_text(text);
    assert(hits.size() == 1);
    assert(index.selected_text(hits.front().start, hits.front().end) == text);
    return hits.front();
}

// Field JP uses regular advances. A deliberately centered asymmetric pair
// independently checks the paint origin, scaling and post-transform clip.
void centered_pair() {
    Scene scene;
    scene.width = scene.height = 64;
    scene.text_nodes.push_back({1, "海12辺"});
    auto shape = std::make_shared<ShapedText>();
    shape->font_size = em;
    shape->x_advance = 16;
    auto& run = shape->runs.emplace_back();
    run.source_begin = 3;
    run.source_end = 5;
    run.glyphs = {{1, 3, 4, 0, 0, 4, 0}, {2, 4, 5, 4, 0, 12, 0}};
    auto& c = scene.commands.emplace_back();
    c.kind = CommandKind::Text;
    c.text_axis = Axis::VerticalCombined;
    c.text = "12";
    c.text_node = 1;
    c.source_begin = 3;
    c.source_end = 5;
    c.box = {20, 10, em, em};
    c.text_x = 24;
    c.text_baseline = 23;
    c.text_scale_x = .5f;
    c.shaped_text = shape;
    auto clusters = text_clusters(scene);
    assert(clusters.size() == 2);
    assert((clusters[0].bounds == Box{24, 10, 2, em}));
    assert((clusters[1].bounds == Box{26, 10, 6, em}));
    const auto caret = SceneTextIndex(scene).caret_geometry({1, 4});
    assert(caret && (caret->bounds == Box{26, 10, 0, em}));
    Command clip{};
    clip.kind = CommandKind::Clip;
    clip.box = {26, 9, 3, 20};
    scene.commands.insert(scene.commands.begin(), clip);
    scene.commands.emplace_back().kind = CommandKind::Restore;
    clusters = text_clusters(scene);
    assert(clusters.size() == 1 && clusters.front().combined_cell == 2);
    assert((clusters.front().bounds == Box{26, 10, 3, em}));
    assert(!hit_test_text(scene, 25, 14, 0) && !hit_test_text(scene, 30, 14, 0));
    const auto hit = hit_test_text(scene, 28, 14, 0);
    assert(hit && (hit->anchor == TextAnchor{1, 5}));
}

// The source is one or more unligated digits or CJK characters. Derive the
// expected hit rectangles from the retained unscaled HarfBuzz advances.
std::vector<std::string> check_cells(const Scene& scene) {
    const SceneTextIndex index(scene);
    const auto clusters = text_clusters(scene);
    std::vector<std::string> result;
    for (std::size_t i = 0; i < scene.commands.size(); ++i) {
        const auto& c = scene.commands[i];
        if (c.kind != CommandKind::Text) continue;
        if (c.text_axis != Axis::VerticalCombined) {
            assert(c.text_scale_x == 1);
            continue;
        }
        result.push_back(c.text);
        assert(c.text_node && c.shaped_text && c.source_end - c.source_begin == c.text.size());
        const auto& shape = *c.shaped_text;
        assert(near(c.box.width, em) && near(c.box.height, em));
        assert(c.text_scale_x > 0 && c.text_scale_x <= 1 && shape.x_advance > 0 && shape.y_advance == 0);
        assert(c.text_x >= c.box.x - .001f && c.text_x + shape.x_advance * c.text_scale_x <= right(c.box) + .001f);
        assert(c.text_baseline > c.box.y && c.text_baseline <= bottom(c.box));
        // Width-specific font forms may already fit without compression.
        assert(near(c.text_scale_x, std::min(1.f, em / shape.x_advance)));
        std::uint32_t next = c.source_begin;
        for (const auto& run : shape.runs) for (const auto& glyph : run.glyphs) {
            assert(!run.right_to_left && glyph.x_advance > 0 && glyph.source_begin == next);
            const TextAnchor a{c.text_node, glyph.source_begin}, b{c.text_node, glyph.source_end};
            const float x = c.text_x + glyph.x * c.text_scale_x;
            const float width = glyph.x_advance * c.text_scale_x;
            const float y = c.box.y + em / 2;
            const auto found = std::find_if(clusters.begin(), clusters.end(), [&](const auto& g) {
                return g.begin == a && g.end == b;
            });
            assert(found != clusters.end() && found->combined_cell == i + 1 && !found->vertical);
            assert(near(found->bounds.x, x) && near(found->bounds.width, width) &&
                   near(found->bounds.y, c.box.y) && near(found->bounds.height, em));
            for (bool trailing : {false, true}) {
                const auto px = x + (trailing ? .75f : .25f) * width;
                const auto hit = index.hit_test(px, y, 0);
                const auto direct = hit_test_text(scene, px, y, 0);
                assert(hit && direct && hit->anchor == (trailing ? b : a) && direct->anchor == hit->anchor);
                assert(hit->cluster_begin == a && hit->cluster_end == b && hit->cluster == found->bounds);
                const auto caret = index.caret_geometry(hit->anchor, trailing);
                assert(caret && caret->combined_cell == i + 1 && !caret->vertical && caret->bounds == hit->caret);
                assert(caret->bounds.width == 0 && near(caret->bounds.height, em));
                assert(near(caret->bounds.x, trailing ? x + width : x));
            }
            const auto part = index.selection_geometry(a, b);
            assert(part.size() == 1 && part[0].combined_cell == i + 1 && part[0].bounds == found->bounds);
            const auto bytes = c.text.substr(a.offset - c.source_begin, b.offset - a.offset);
            assert(index.selected_text(a, b) == bytes);
            if (bytes.size() > 1 && (bytes[1] & 0xc0) == 0x80)
                assert(!index.caret_geometry({a.node, a.offset + 1}));
            next = glyph.source_end;
        }
        assert(next == c.source_end);
    }
    return result;
}

void mixed(const Chapter& c) {
    const auto scene = c.render("<p>春<span class='cell'>2026</span>年"
        "<span style='text-combine-upright:digits'>7月12日345月</span>"
        "<span style='text-combine-upright:digits 2'>34年1234日</span>"
        "<span style='text-combine-upright:digits 3'>567月9876日</span>"
        "<span style='text-combine-upright:digits 4'>1357日12345</span>"
        "<span class='cell'>海辺</span>駅</p>");
    const std::string text = "春2026年7月12日345月34年1234日567月9876日1357日12345海辺駅";
    const SceneTextIndex index(scene);
    const auto range = unique(index, text);
    assert(index.selected_text(range.end, range.start) == text);
    const auto cells = check_cells(scene);
    if (c.mode == WritingMode::HorizontalTb) {
        assert(cells.empty());
        for (const auto& cmd : scene.commands)
            if (cmd.kind == CommandKind::Text) assert(cmd.text_axis == Axis::Horizontal);
        return;
    }
    assert((cells == std::vector<std::string>{"2026", "7", "12", "34", "567", "1357", "海辺"}));
    const auto mark = unique(index, "2026");
    const auto year = unique(index, "年7");
    const auto before = index.caret_geometry(mark.start, true);
    const auto after = index.caret_geometry(year.start);
    assert(before && after && before->vertical && after->vertical);
    assert(!before->combined_cell && !after->combined_cell);
    assert(before->bounds.height == 0 && after->bounds.height == 0);
    const auto entire = index.selection_geometry(range.start, range.end);
    assert(std::count_if(entire.begin(), entire.end(), [](const auto& item) {
        return item.combined_cell != 0;
    }) == static_cast<std::ptrdiff_t>(cells.size()));
    for (const auto& item : entire) assert(item.vertical == !item.combined_cell);
}

void controls(const Chapter& c) {
    const auto combine = [&](const std::string& source) {
        return c.render("<p>春<span class='cell'>" + source + "</span>日</p>");
    };
    // Collapsing whitespace changes the measured width but the cluster
    // still owns the complete original UTF-8 interval.
    const std::string spaces = " \t \n ";
    const auto scene = combine("12" + spaces + "34");
    assert(check_cells(scene) == std::vector<std::string>{"12" + spaces + "34"});
    const auto glyphs = text_clusters(scene);
    const auto middle = std::find_if(glyphs.begin(), glyphs.end(), [](const auto& g) {
        return g.combined_cell && g.begin.offset == 2;
    });
    assert(middle != glyphs.end() && middle->end.offset == 2 + spaces.size());
    const SceneTextIndex index(scene);
    assert(index.selected_text(middle->begin, middle->end) == spaces);
    assert(index.find_text("12 34").size() == 1);

    // A markup isolate changes the paragraph's bidi context, not the
    // source used to shape or select the enclosed and following digits.
    const auto isolated = combine("<bdi>1</bdi>2");
    const SceneTextIndex split(isolated);
    (void)unique(split, "春12日");
    for (const auto* digit : {"1", "2"}) {
        const auto range = unique(split, digit);
        const auto selection = split.selection_geometry(range.start, range.end);
        assert(selection.size() == 1);
        const auto& b = selection.front().bounds;
        const auto hit = split.hit_test(b.x + b.width / 2, b.y + b.height / 2, 0);
        assert(hit && split.selected_text(hit->cluster_begin, hit->cluster_end) == digit);
    }

    // A control by itself owns bytes, never a visible square between the
    // two ideographs or a hit rectangle covering part of the second one.
    const auto empty = combine("\u200e");
    const SceneTextIndex hidden(empty);
    (void)unique(hidden, "春\u200e日");
    const auto geometry = [&](const std::string& source) {
        const auto range = unique(hidden, source);
        return hidden.selection_geometry(range.start, range.end);
    };
    const auto spring = geometry("春").at(0).bounds;
    const auto day = geometry("日").at(0).bounds;
    assert(near(spring.x, day.x) && near(bottom(spring), day.y));
    assert(geometry("\u200e").empty());

    struct Sample { std::string source; std::size_t visible, rtl; };
    for (const auto& test : std::vector<Sample>{{"1\u200e2", 2, 0}, {"\u206612\u2069", 2, 0},
            {"12\u200d34", 4, 0}, {"1\u202e23\u202c4", 4, 2}}) {
        const auto mixed = combine(test.source);
        const SceneTextIndex interaction(mixed);
        const auto cell = std::find_if(mixed.commands.begin(), mixed.commands.end(),
            [](const auto& cmd) { return cmd.text_axis == Axis::VerticalCombined; });
        assert(cell != mixed.commands.end());
        assert(interaction.selected_text({cell->text_node, cell->source_begin},
                                        {cell->text_node, cell->source_end}) == test.source);
        std::size_t visible = 0, rtl = 0;
        float end = cell->text_x;
        for (const auto& cluster : text_clusters(mixed)) {
            if (!cluster.combined_cell) continue;
            const auto& b = cluster.bounds;
            assert(near(b.x, end));
            end = right(b);
            const auto hit = interaction.hit_test(b.x + .25f * b.width, b.y + b.height / 2, 0);
            assert(hit && hit->anchor == (cluster.right_to_left ? cluster.end : cluster.begin));
            assert(hit->right_to_left == cluster.right_to_left && near(hit->caret.x, b.x));
            ++visible;
            rtl += cluster.right_to_left;
        }
        assert(visible == test.visible && rtl == test.rtl);
    }
}

void ruby(const Chapter& c, bool explicit_base) {
    // Two pairs share one ruby element. Their annotations have different
    // lengths and must remain centered over their own bases.
    const auto base = [&](const std::string& text) { return explicit_base ? "<rb>" + text + "</rb>" : text; };
    const auto scene = c.render("<p><ruby style='ruby-position:over'>" + base("海") + "<rt>うみ</rt>" +
        base("辺") + "<rt>べ</rt></ruby><ruby style='ruby-position:under'>" + base("駅") +
        "<rt>えき</rt></ruby></p>");
    const SceneTextIndex index(scene);
    (void)unique(index, "海うみ辺べ駅えき");
    const auto bounds = [&](const std::string& text) {
        const auto range = unique(index, text);
        const auto items = index.selection_geometry(range.start, range.end);
        assert(items.size() == 1 && !items.front().combined_cell);
        return items.front().bounds;
    };
    // Horizontal rows touch at the em boxes of the faces that draw them:
    // CJK faces have .88 em above the baseline.
    const auto em = [&](const std::string& text) {
        std::pair<float, float> out{1e6f, -1e6f};
        for (const auto& item : scene.commands) {
            if (item.kind != CommandKind::Text || item.text.empty() || text.find(item.text) == text.npos) continue;
            const float size = item.shaped_text->font_size, top = item.text_baseline - .88f * size;
            out = {std::min(out.first, top), std::max(out.second, top + size)};
        }
        assert(out.first < out.second);
        return out;
    };
    const auto pair = [&](const std::string& base, const std::string& annotation, bool over) {
        const auto b = bounds(base), a = bounds(annotation);
        if (c.mode == WritingMode::HorizontalTb) {
            assert(over ? em(annotation).second <= em(base).first + .001f : em(annotation).first >= em(base).second - .001f);
            assert(near(a.x + a.width / 2, b.x + b.width / 2));
        } else {
            assert(over ? a.x >= right(b) - .001f : right(a) <= b.x + .001f);
            assert(near(a.y + a.height / 2, b.y + b.height / 2));
        }
    };
    pair("海", "うみ", true);
    pair("辺", "べ", true);
    pair("駅", "えき", false);
}

void alignment(const Chapter& c) {
    // Follow the inline axis in all three writing modes. Distribute
    // remaining measure between real characters and on the outer edges.
    const auto start = [&](Box b) { return c.mode == WritingMode::HorizontalTb ? b.x : b.y; };
    const auto extent = [&](Box b) { return c.mode == WritingMode::HorizontalTb ? b.width : b.height; };
    for (const std::string align : {"start", "center", "space-around", "space-between"}) {
        const auto scene = c.render("<p><ruby style='ruby-align:" + align +
            "'><rb>海</rb><rb>辺</rb><rt>うみ</rt></ruby></p>");
        const SceneTextIndex index(scene);
        (void)unique(index, "海辺うみ");
        const auto box = [&](const std::string& text) {
            const auto range = unique(index, text);
            auto selected = index.selection_geometry(range.start, range.end);
            assert(selected.size() == 1);
            return selected.front().bounds;
        };
        const auto a = box("海"), b = box("辺"), u = box("う"), m = box("み");
        const auto before = start(u) - start(a);
        const auto between = start(m) - start(u) - extent(u);
        const auto after = start(b) + extent(b) - start(m) - extent(m);
        assert(before >= 0 && between >= 0 && after >= 0);
        if (align == "start") assert(!before && !between && after > 0);
        if (align == "center") assert(before > 0 && near(before, after) && !between);
        if (align == "space-around") assert(before > 0 && near(before, after) && near(2 * before, between));
        if (align == "space-between") assert(!before && !after && between > 0);
    }
    // Explicit parallel rb/rt sequences have different visual pairing
    // and document order. A quote must retain the document order.
    const auto pairs = c.render("<p><ruby><rb>海</rb><rb>辺</rb><rt>うみ</rt><rt>べ</rt></ruby></p>");
    const SceneTextIndex index(pairs);
    (void)unique(index, "海辺うみべ");
}

void pages(const Chapter& c) {
    // Twelve adjacent lines, two per column. At zero leading the horizontal
    // ink of neighboring combinations touches across the vertical lines.
    std::string body = "<p>", text;
    for (unsigned i = 0; i < 12; ++i) {
        if (i) body += "<br/>";
        body += "海<span class='cell'>2026</span>辺";
        text += "海2026辺";
    }
    const auto scene = c.render(body + "</p>", true);
    assert(scene.column_fragments.size() == 6 && scene.height == 3 * 8 * em);
    const SceneTextIndex index(scene);
    const auto range = unique(index, text);
    const auto check = [&](const Scene& window, std::size_t expected) {
        assert(check_cells(window).size() == expected);
        const auto selected = SceneTextIndex(window).selection_geometry(range.start, range.end);
        const auto boxes = selection_boxes(window, range.start, range.end);
        assert(selected.size() == boxes.size());
        std::size_t count = 0;
        for (std::size_t i = 0; i < selected.size(); ++i) {
            const auto& item = selected[i];
            assert(item.bounds == boxes[i] && item.column_fragment && item.column_fragment <= window.column_fragments.size());
            if (!item.combined_cell) {
                assert(item.vertical);
                continue;
            }
            ++count;
            const auto& owner = window.commands.at(item.combined_cell - 1);
            const auto& track = window.column_fragments.at(item.column_fragment - 1);
            assert(owner.text_axis == Axis::VerticalCombined && !item.vertical);
            assert(track.command_begin < item.combined_cell && track.command_end >= item.combined_cell);
            assert(near(item.bounds.x, owner.text_x) && near(item.bounds.y, owner.box.y));
            assert(near(item.bounds.width, owner.shaped_text->x_advance * owner.text_scale_x) &&
                   near(item.bounds.height, em));
        }
        assert(count == expected);
    };
    check(scene, 12);
    for (unsigned page = 0; page < 3; ++page) {
        const float y = page * 8 * em;
        check(project_scene_window(scene, y, y + 8 * em), 4);
        const auto lower = project_scene_window(scene, y + 4 * em, y + 8 * em);
        check(deserialize_scene(serialize_scene(lower)), 2);
    }
}

// An underline is on the left of Chinese and on the right of Japanese and
// Korean, whichever way the lines go, and an overline is opposite to it.
void side_lines(const Chapter& chapter) {
    struct Case { const char *language, *css; bool right; };
    for (const auto& [language, css, on_right] : {
             Case{"zh", "underline", false}, Case{"en", "underline", false}, Case{"ja", "underline", true},
             Case{"ko-KR", "underline", true}, Case{"zh", "overline", true}, Case{"ja", "overline", false},
             Case{"ja", "underline;text-underline-position:left", false},
             Case{"zh", "underline;text-underline-position:right", true}}) {
        const auto scene = chapter.render("<p>海</p><p lang='" + std::string(language) +
            "'><span style='text-decoration:" + css + "'>波</span></p><p>辺</p>");
        const Command *text = nullptr, *line = nullptr;
        for (const auto& c : scene.commands) {
            if (c.kind == CommandKind::Text && c.text == "波") text = &c;
            if (c.kind == CommandKind::TextDecoration) line = &c;
        }
        assert(text && line && line->box.height >= em - .01f);
        const float gap = on_right ? line->box.x - right(text->box) : text->box.x - right(line->box);
        assert(gap > -.01f && gap < 1);
    }
}
} // namespace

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
    centered_pair();
    for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        for (auto mode : {WritingMode::HorizontalTb, WritingMode::VerticalRl, WritingMode::VerticalLr}) {
            Chapter chapter{fonts, strategy, mode};
            mixed(chapter);
            ruby(chapter, false);
            ruby(chapter, true);
            alignment(chapter);
            if (mode != WritingMode::HorizontalTb) {
                controls(chapter);
                pages(chapter);
                side_lines(chapter);
            }
        }
    }
}
