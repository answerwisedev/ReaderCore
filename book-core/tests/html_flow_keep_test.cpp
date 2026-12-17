#if defined(NDEBUG)
#error "Flow keep tests require assertions"
#endif
#include "book/core/html_flow.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;
using Pages = std::vector<std::string>;
constexpr auto revision = "field-jp-keep-v1";
constexpr float line = 20, measure = 192, epsilon = .001f;

struct Cancel {};
struct Host final : Platform {
    std::uint32_t id = 0;
    bool cancel = false;
    void check_cancelled() const override { if (cancel) throw Cancel{}; }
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

std::string joined(const Pages& pages) {
    std::string all;
    for (const auto& page : pages) all += page;
    return all;
}

// Isolate block-axis decisions from word breaking. Explicit line breaks have
// no DOM text bytes. Each line is short enough to fit all three inline axes.
struct Chapter {
    const FlowFontResolver& fonts;
    ParagraphStrategy strategy;
    WritingMode mode;

    bool vertical() const { return mode != WritingMode::HorizontalTb; }
    float height(float extent) const { return vertical() ? measure : extent; }

    FlowCursor open(const std::string& body, float extent, Host& host, FlowOptions options = {}) const {
        options.paragraph = strategy;
        const std::string writing = !vertical() ? "horizontal-tb" :
            mode == WritingMode::VerticalRl ? "vertical-rl" : "vertical-lr";
        const auto source = "<html lang='ja'><style>html{writing-mode:" + writing + "}"
            "body,p,h1,h2,h3,h4,h5,h6{font:16px/20px serif;padding:0;margin:0;orphans:1;widows:1}"
            "</style><body>" + body + "</body></html>";
        return FlowCursor(source, "keep.xhtml", vertical() ? extent : measure, height(extent), host, fonts, options);
    }

    Pages inspect(const Scene& scene, float extent, const std::string& expected) const {
        const auto h = height(extent);
        Pages pages(static_cast<std::size_t>(scene.height / h));
        assert(scene.warnings.empty() && !pages.empty() && scene.height == pages.size() * h);
        std::map<std::uint32_t, std::string> painted;
        float previous = -1;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text) continue;
            const auto& b = c.box;
            const auto p = static_cast<std::size_t>(b.y / h);
            assert(p < pages.size() && b.x >= 0 && b.y >= 0 && b.width > 0 && b.height > 0);
            assert(b.x + b.width <= scene.width + epsilon && b.y + b.height <= (p + 1) * h + epsilon);
            const auto local = !vertical() ? b.y - p * h :
                mode == WritingMode::VerticalRl ? scene.width - b.x - b.width : b.x;
            const auto position = extent * p + local;
            assert(position + epsilon >= previous);
            previous = position;
            assert(c.text_node && c.shaped_text && !c.shaped_text->runs.empty());
            auto& text = painted[c.text_node];
            assert(c.source_begin == text.size() && c.source_end == c.source_begin + c.text.size());
            text += c.text;
            pages[p] += c.text;
        }
        assert(!painted.empty() && joined(pages) == expected);
        for (const auto& page : pages) assert(!page.empty());
        for (const auto& [id, text] : painted) {
            const auto n = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                        [=](const auto& v) { return v.id == id; });
            assert(n != scene.text_nodes.end() && n->text == text);
        }
        const TextAnchor start{painted.begin()->first, 0};
        const TextAnchor end{painted.rbegin()->first, static_cast<std::uint32_t>(painted.rbegin()->second.size())};
        assert(SceneTextIndex(scene).selected_text(start, end) == expected);
        return pages;
    }

    Scene verify(const std::string& body, const Pages& wanted, float extent = 4 * line,
                 bool flexible = false) const {
        Host host;
        auto cursor = open(body, extent, host);
        assert(cursor.writing_mode() == mode);
        struct Prefix { Scene scene; std::vector<std::uint8_t> checkpoint; };
        std::vector<Prefix> saved;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= 64);
            if (!cursor.done()) saved.push_back({cursor.scene(), cursor.checkpoint(revision)});
        }
        assert(cursor.done() && cursor.pages_emitted() == saved.size() + 1);
        const auto reference = serialize_scene(cursor.scene());
        const auto cached = deserialize_scene(reference);
        assert(serialize_scene(cached) == reference);
        const auto actual = inspect(cached, extent, joined(wanted));
        if (!flexible) assert(actual == wanted);
        for (std::size_t i = 0; i < saved.size(); ++i) {
            const auto& [prefix, bytes] = saved[i];
            // A later keep decision cannot retroactively change already
            // published commands, anchors or fragmentation boundaries.
            auto earlier = cached;
            earlier.height = prefix.height;
            earlier.commands.resize(prefix.commands.size());
            earlier.flow_fragments.resize(prefix.flow_fragments.size());
            earlier.anchors.resize(prefix.anchors.size());
            earlier.fragmentation_breaks.resize(prefix.fragmentation_breaks.size());
            assert(serialize_scene(earlier) == serialize_scene(prefix));

            Host fresh;
            auto resumed = open(body, extent, fresh);
            throws<std::invalid_argument>([&] { resumed.restore(bytes, "other-font"); });
            resumed.restore(bytes, revision);
            assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == bytes);
            fresh.cancel = true;
            throws<Cancel>([&] { resumed.next(); });
            assert(resumed.checkpoint(revision) == bytes);
            fresh.cancel = false;
            assert(serialize_scene(resumed.finish()) == reference);
        }
        return cached;
    }
};

const std::string three = "<p>A<br/>B<br/>C</p>";
const std::string two = "<p>A<br/>B</p>";

void headings(const Chapter& c) {
    for (unsigned level = 1; level <= 6; ++level) {
        const auto tag = "h" + std::to_string(level);
        c.verify(three + "<" + tag + ">H</" + tag + "><p>D</p>", {"ABC", "HD"});
    }
    c.verify("<p>海<br/>辺<br/>の</p><h2>駅</h2><p>風の音</p>", {"海辺の", "駅風の音"});
    c.verify(three + "<h1 style='break-after:auto'>H</h1><p>D</p>", {"ABCH", "D"});
    c.verify(three + "<h2 style='page-break-after:auto'>H</h2><p>D</p>", {"ABCH", "D"});
    c.verify(three + "<h1>H</h1>", {"ABCH"});
    c.verify(two + "<h2>H</h2><h3>I</h3><p>D</p>", {"AB", "HID"});
    c.verify("<p>A</p><h2>H</h2><h3>I</h3><p>D</p>", {"AHID"});
    c.verify(two + "<h2 style='break-inside:avoid'>H<br/>I</h2><p>D</p>", {"AB", "HID"});

    // There is room for the heading and one line of prose. Keep only what
    // the following block needs, leaving no avoidable hole before the title.
    c.verify(two + "<h1>H</h1><p>D<br/>E<br/>F</p>", {"ABHD", "EF"});
    c.verify(two + "<h1>H</h1><p style='orphans:2'>D<br/>E<br/>F</p>", {"AB", "HDEF"});
    c.verify(two + "<h1>H</h1><p style='break-inside:avoid'>D<br/>E<br/>F</p>", {"AB", "HDEF"});
    const std::string pair = "<p>A</p><h1>H</h1><p style='orphans:2;widows:2'>D<br/>E<br/>F";
    c.verify(pair + "</p>", {"A", "HDEF"});
    c.verify(pair + "<br/>G</p>", {"AHDE", "FG"});
}

void margins(const Chapter& c) {
    // Adjacent positive margins collapse to the larger value. One unit less
    // than the exact-fit extent must move both blocks, with no leading gap
    // carried over from the preceding page.
    const auto body = two + "<h2 id='title' style='margin:7px'>H</h2>"
                            "<p style='margin:5px'>D</p>";
    constexpr float fit = 4 * line + 7 + 7;
    c.verify(body, {"ABHD"}, fit);
    const auto moved = c.verify(body, {"AB", "HD"}, fit - 1);
    const auto title = SceneInteractionIndex(moved).element_anchor("title");
    assert(title && title->bounds.y >= c.height(fit - 1));
    const auto& b = title->bounds;
    if (!c.vertical()) assert(b.y == c.height(fit - 1));
    else if (c.mode == WritingMode::VerticalRl) assert(b.x + b.width == moved.width);
    else assert(b.x == 0);
}

void author_rules(const Chapter& c) {
    c.verify(three + "<p>H</p><p>D</p>", {"ABCH", "D"});
    for (const std::string rule : {"break-after:avoid", "break-after:avoid-page", "page-break-after:avoid"})
        c.verify(three + "<p style='" + rule + "'>H</p><p>D</p>", {"ABC", "HD"});
    for (const std::string rule : {"break-before:avoid", "break-before:avoid-page", "page-break-before:avoid"})
        c.verify(three + "<p>H</p><p style='" + rule + "'>D</p>", {"ABC", "HD"});
    c.verify(two + "<p style='break-after:avoid'>X</p><p>Y</p>"
                   "<p style='break-before:avoid'>Z</p>", {"AB", "XYZ"});

    // A forced boundary in either direction wins, even if the entire chain
    // would fit. No empty page is inserted for two coincident requests.
    c.verify("<p>A</p><h1>H</h1><p style='break-before:page'>D</p>", {"AH", "D"});
    c.verify("<p>A</p><h1 style='break-after:page'>H</h1>"
             "<p style='break-before:avoid'>D</p>", {"AH", "D"});
    c.verify("<p style='break-after:avoid'>A</p><p style='page-break-before:always'>D</p>", {"A", "D"});
    c.verify("<p style='page-break-after:always'>A</p><h1 style='break-before:page'>H</h1>"
             "<p>D</p>", {"A", "HD"});
}

void retreat(const Chapter& c) {
    // Move the smallest *legal* suffix. The first page of the longer version
    // is already published when the paragraph reaches its following block.
    for (bool using_after : {false, true}) {
        const std::string a = using_after ? "break-after:avoid" : "";
        const std::string b = using_after ? "" : "break-before:avoid";
        const auto begin = "<p id='long' style='orphans:2;widows:2;" + a + "'>A<br/>B<br/>C<br/>D";
        const auto end = "</p><p id='next' style='" + b + "'>X</p>";
        const auto split = c.verify(begin + end, {"AB", "CDX"});
        const auto anchor = SceneInteractionIndex(split).element_anchor("long");
        assert(anchor && (c.vertical() ? anchor->bounds.width : anchor->bounds.height) == 2 * line);
        c.verify(begin + "<br/>E<br/>F<br/>G<br/>H" + end, {"ABCD", "EF", "GHX"});
        c.verify(begin + "<br/>E<br/>F<br/>G<br/>H<br/>I<br/>J<br/>K<br/>L</p>"
                 "<p style='break-inside:avoid;" + b + "'>X<br/>Y</p>",
                 {"ABCD", "EFGH", "IJ", "KLXY"});
    }
}

void empty_prefix(const Chapter& c) {
    // The empty target is transparent for keeping a heading with its text,
    // but still has a destination on the new sheet after rollback.
    const auto moved = c.verify(three + "<h2>H</h2><p id='jump'></p><p id='body'>D</p>",
                                {"ABC", "HD"});
    const SceneInteractionIndex index(moved);
    const auto jump = index.element_anchor("jump");
    const auto body = index.element_anchor("body");
    assert(jump && body && jump->bounds.y >= c.height(4 * line));
    assert(std::count_if(moved.anchors.begin(), moved.anchors.end(),
                        [](const auto& a) { return a.id == "jump"; }) == 1);
    if (!c.vertical()) assert(jump->bounds.y == body->bounds.y);
    else if (c.mode == WritingMode::VerticalRl)
        assert(jump->bounds.x + jump->bounds.width == body->bounds.x + body->bounds.width);
    else assert(jump->bounds.x == body->bounds.x);

    // A blank line fits after H, but it cannot count as the opening line
    // of prose, even when the line breaks fill a separate paragraph.
    c.verify(three + "<h2>H</h2><p><br/>D</p>", {"ABC", "HD"}, 5 * line);
    c.verify(three + "<h2>H</h2><p><br/><br/></p><p>D</p>", {"ABC", "HD"}, 5 * line);

    // The second sheet starts with a line break and F. Moving F alone to
    // stay with the following block would leave an entirely blank sheet.
    const auto scene = c.verify("<p style='break-after:avoid'>A<br/>B<br/>C<br/>D<br/>E<br/><br/>F</p>"
                                "<p style='break-inside:avoid'>1<br/>2<br/>3<br/>4</p>",
                                {"ABCDE", "F", "1234"}, 5 * line, true);
    const auto f = std::find_if(scene.commands.begin(), scene.commands.end(),
                                [](const auto& cmd) { return cmd.text == "F"; });
    assert(f != scene.commands.end());
    assert(f->box.y >= c.height(5 * line) && f->box.y < 2 * c.height(5 * line));

    // A trailing line break occupies the first line of the next sheet.
    // A following paragraph taller than a page must still make progress
    // there, preserving that line rather than publishing it as a blank page.
    c.verify("<p>A<br/>B<br/>C<br/>D<br/>E<br/><br/></p>"
             "<p style='break-inside:avoid'>1<br/>2<br/>3<br/>4<br/>5<br/>6</p>",
             {"ABCDE", "1234", "56"}, 5 * line);

    if (!c.vertical()) {
        // An empty target does not occupy the sheet. Delaying the very
        // first float to protect it would retry on another empty sheet.
        const auto floated = c.verify("<p id='jump'></p><p style='break-inside:avoid;break-after:avoid'>"
                                      "<img src='x.svg' style='float:left;width:60px;height:75px'/>"
                                      "A<br/>B<br/>C<br/>D</p><p>Tail</p>", {"ABCD", "Tail"}, 94);
        const auto is_image = [](const auto& cmd) { return cmd.kind == CommandKind::Image; };
        assert(std::count_if(floated.commands.begin(), floated.commands.end(), is_image) == 1);
        const auto image = std::find_if(floated.commands.begin(), floated.commands.end(), is_image);
        assert(image->box.y == 0 && image->box.width == 60 && image->box.height == 75);
        for (const auto& cmd : floated.commands)
            if (cmd.kind == CommandKind::Text && cmd.box.y < 75) assert(cmd.box.x >= 60);
    }
}

void long_chain(const Chapter& c) {
    // A chain taller than a fresh page can relax its avoid edges. Progress
    // and exact source coverage matter more than picking a particular edge.
    std::string body, text;
    constexpr int items = 49;
    for (int i = 0; i < items - 1; ++i) {
        const auto label = std::to_string(i);
        body += "<p style='break-after:avoid'>" + label + "</p>";
        text += label;
    }
    body += "<p>Last</p>";
    const auto scene = c.verify(body, {text + "Last"}, 3 * line, true);
    const auto count = scene.height / c.height(3 * line);
    // At most three fit. Allow an unused line per page but not one sheet
    // per item when there is room to make progress in pairs.
    assert(count >= (items + 2) / 3 && count <= (items + 1) / 2);
    // Both avoid edges cannot fit. Preserve the final heading with the
    // first actual line of prose, without creating a third page.
    c.verify("<h1>H</h1><h2>I</h2><p>D</p>", {"H", "ID"}, 2 * line);
    c.verify("<h1>H</h1><h2>I</h2><p>D</p>", {"H", "I", "D"}, line);
}

void retry(const Chapter& c) {
    const auto body = three + "<h2 id='title'>H</h2><p>D</p>";
    const auto baseline = c.verify(body, {"ABC", "HD"});
    Host host;
    auto fail = LayoutStage::PreviewLayoutFrontier;
    FlowOptions options;
    options.stage_ready = [&](LayoutStage stage) { if (stage == fail) throw Cancel{}; };
    auto cursor = c.open(body, 4 * line, host, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.pages_emitted() && cursor.scene().commands.empty() && cursor.scene().anchors.empty());
    fail = LayoutStage::LayoutComplete;
    assert(cursor.next() && !cursor.done());
    assert(!SceneInteractionIndex(cursor.scene()).element_anchor("title"));
    const auto prefix = cursor.checkpoint(revision);
    throws<Cancel>([&] { cursor.next(); });
    assert(cursor.checkpoint(revision) == prefix && cursor.pages_emitted() == 1);
    fail = LayoutStage::PreviewLayoutFrontier;
    assert(serialize_scene(cursor.finish()) == serialize_scene(baseline));
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    std::ifstream file(argv[1], std::ios::binary);
    assert(file);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    const FlowFontResolver fonts = [&](std::uint32_t) {
        return FlowFonts{{face}, {GlyphFont{"FieldJP", 0, 400, false, {}}}};
    };
    for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        for (auto mode : {WritingMode::HorizontalTb, WritingMode::VerticalRl, WritingMode::VerticalLr}) {
            const Chapter chapter{fonts, strategy, mode};
            headings(chapter);
            margins(chapter);
            author_rules(chapter);
            retreat(chapter);
            empty_prefix(chapter);
            long_chain(chapter);
            retry(chapter);
        }
    }
}
