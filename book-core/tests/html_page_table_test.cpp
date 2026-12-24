#if defined(NDEBUG)
#error "Table tests require assertions"
#endif
#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"
#include "../src/html_checkpoint.h" // wire primitives for checksummed negative fixtures

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;
constexpr float epsilon = .001f;
constexpr auto revision = "field-jp-table-v1";

struct Cancel {};
struct Host final : Platform {
    std::uint32_t id = 0;
    mutable int remaining = -1;
    void check_cancelled() const override {
        if (remaining == 0) throw Cancel{};
        if (remaining > 0) --remaining;
    }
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

float right(const Box& b) { return b.x + b.width; }
float bottom(const Box& b) { return b.y + b.height; }
unsigned page(const Box& b, float height) { return static_cast<unsigned>(b.y / height); }

const Box& anchor(const Scene& scene, const std::string& id) {
    const auto match = [&](const auto& a) { return a.id == id; };
    assert(std::count_if(scene.anchors.begin(), scene.anchors.end(), match) == 1);
    const auto& box = std::find_if(scene.anchors.begin(), scene.anchors.end(), match)->bounds;
    assert(box.width > 0 && box.height > 0);
    return box;
}

const Command& word(const Scene& scene, const std::string& value) {
    const auto match = [&](const auto& c) {
        return c.kind == CommandKind::Text && c.text_node && c.text == value;
    };
    assert(std::count_if(scene.commands.begin(), scene.commands.end(), match) == 1);
    return *std::find_if(scene.commands.begin(), scene.commands.end(), match);
}

    // The fixtures have no collapsible text. Commands from two cells can interleave
// across physical pages, but each cell must paint all its UTF-8 bytes exactly once.
void content(const Scene& scene, float width, float height, const std::string& expected,
             bool continuous = false) {
    assert(scene.warnings.empty());
    if (!continuous) assert(scene.width == width);
    else assert(scene.width >= width);
    std::map<std::uint32_t, std::string> painted;
    std::vector<Box> cells;
    SceneTextIndex index(scene);
    for (const auto& c : scene.commands) {
        const auto& b = c.box;
        assert(b.x >= 0 && b.y >= 0 && b.width >= 0 && b.height >= 0);
        assert(right(b) <= scene.width + epsilon && bottom(b) <= scene.height + epsilon);
        if (!continuous) assert(bottom(b) <= (page(b, height) + 1) * height + epsilon);
        if (c.kind != CommandKind::Text) continue;
        assert(b.width > 0 && b.height > 0 && c.shaped_text && !c.shaped_text->runs.empty());
        for (const auto& other : cells)
            assert(right(other) <= b.x + epsilon || right(b) <= other.x + epsilon ||
                   bottom(other) <= b.y + epsilon || bottom(b) <= other.y + epsilon);
        cells.push_back(b);
        const auto hit = index.hit_test(b.x + b.width / 2, b.y + b.height / 2, 0);
        if (!c.text_node) {
            assert(!c.source_begin && !c.source_end && !hit);
            assert(c.text == "Key" || c.text == "Tide");
            continue;
        }
        assert(hit && hit->anchor.node == c.text_node);
        auto& source = painted[c.text_node];
        assert(c.source_begin == source.size() && c.source_end == c.source_begin + c.text.size());
        source += c.text;
    }
    assert(!painted.empty());
    std::string actual;
    for (const auto& [id, text] : painted) {
        const auto original = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                            [&](const auto& n) { return n.id == id; });
        assert(original != scene.text_nodes.end() && original->text == text);
        actual += text;
    }
    assert(actual == expected);
    const TextAnchor start{painted.begin()->first, 0};
    const TextAnchor end{painted.rbegin()->first, static_cast<std::uint32_t>(painted.rbegin()->second.size())};
    assert(index.selected_text(start, end) == expected && index.selected_text(end, start) == expected);
}

struct Chapter {
    const FontResolver& fonts;
    ParagraphStrategy strategy;
    std::string body;
    float height;
    float width = 192;

    PageCursor open(Host& host, PageOptions options = {}) const {
        options.paragraph = strategy;
        const auto source = "<html lang='ja'><style>"
            "body,p,table,thead,tbody,tr,th,td{margin:0;padding:0;border:0;font:16px/20px serif;"
            "orphans:1;widows:1;text-align:left;vertical-align:top}"
            "table{border-spacing:0;width:100%;table-layout:fixed}"
            "</style><body>" + body + "</body></html>";
        return PageCursor(source, "table.xhtml", width, height, host, fonts, options);
    }

    Scene verify(const std::string& expected) const {
        Host host;
        auto cursor = open(host);
        std::vector<std::vector<std::uint8_t>> snapshots;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= 32);
            if (!cursor.done()) snapshots.push_back(cursor.checkpoint(revision));
        }
        assert(cursor.done() && cursor.scene().height == (snapshots.size() + 1) * height);
        content(cursor.scene(), width, height, expected);
        const auto reference = serialize_scene(cursor.scene());
        auto replay = deserialize_scene(reference);
        assert(serialize_scene(replay) == reference);
        content(replay, width, height, expected);
        for (std::size_t i = 0; i < snapshots.size(); ++i) {
            const auto& saved = snapshots[i];
            Host fresh;
            auto resumed = open(fresh);
            throws<std::invalid_argument>([&] { resumed.restore(saved, "other-font"); });
            resumed.restore(saved, revision);
            assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == saved);
            fresh.remaining = 0;
            throws<Cancel>([&] { resumed.next(); });
            assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == saved);
            fresh.remaining = -1;
            assert(serialize_scene(resumed.finish()) == reference);
        }
        return replay;
    }
};

const std::string heading =
    "<thead><tr id='labels'><th id='key'>Key</th><th>Tide</th></tr></thead>";

// Each repeated heading must paint once on every table page. Only the
// original header has source anchors and can be selected or found in search.
void check_headers(const Scene& scene, float height, const std::set<unsigned>& expected) {
    const auto first = *expected.begin();
    for (auto id : {"log", "labels", "key"}) assert(page(anchor(scene, id), height) == first);
    SceneTextIndex index(scene);
    for (auto label : {"Key", "Tide"}) {
        std::set<unsigned> pages;
        for (const auto& c : scene.commands) {
            if (c.kind != CommandKind::Text || c.text != label) continue;
            const auto p = page(c.box, height);
            assert(pages.insert(p).second);
            assert((p == first) == (c.text_node != 0));
        }
        assert(pages == expected);
        const auto hits = index.find_text(label);
        assert(hits.size() == 1);
        const auto& range = hits.front();
        const auto boxes = index.selection_geometry(range.start, range.end);
        assert(!boxes.empty());
        for (const auto& b : boxes) assert(page(b.bounds, height) == first);
    }
}

void repeated_headers(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<p>Before</p><table id='log'>" + heading + "<tbody>", 100};
    std::string expected = "BeforeKeyTide";
    for (int i = 0; i < 12; ++i) {
        const auto n = std::to_string(i);
        chapter.body += "<tr id='row" + n + "'><td>A" + n + "</td><td id='cell" + n +
                        "'>B" + n + "</td></tr>";
        expected += "A" + n + "B" + n;
    }
    chapter.body += "</tbody></table><p>After</p>";
    const auto scene = chapter.verify(expected + "After");
    std::set<unsigned> pages;
    float previous = bottom(word(scene, "Key").box);
    assert(bottom(word(scene, "Before").box) <= word(scene, "Key").box.y);
    for (int i = 0; i < 12; ++i) {
        const auto n = std::to_string(i);
        const auto& a = word(scene, "A" + n).box;
        const auto& b = word(scene, "B" + n).box;
        assert(a.y >= previous && a.y == b.y && right(a) <= b.x);
        const auto p = page(a, chapter.height);
        assert(page(anchor(scene, "row" + n), chapter.height) == p);
        assert(page(anchor(scene, "cell" + n), chapter.height) == p);
        pages.insert(p);
        previous = bottom(b);
    }
    assert(pages.size() >= 3 && word(scene, "After").box.y >= previous);
    check_headers(scene, chapter.height, pages);
}

void partial_row(const FontResolver& fonts, ParagraphStrategy strategy) {
    std::string left, right_cell = "赤";
    for (int i = 0; i < 12; ++i) left += "海辺の駅から";
    for (int i = 0; i < 8; ++i) right_cell += "風の音";
    left += "青";
    Chapter chapter{fonts, strategy, "<table id='log'>" + heading +
        "<tbody><tr id='long'><td id='left'>" + left + "</td><td id='right'>" +
        right_cell + "</td></tr></tbody></table>", 82};
    const auto expected = "KeyTide" + left + right_cell;
    const auto scene = chapter.verify(expected);
    const auto pages = static_cast<unsigned>(scene.height / chapter.height);
    assert(pages >= 4);
    std::set<unsigned> rows;
    for (unsigned p = 0; p < pages; ++p) rows.insert(p);
    check_headers(scene, chapter.height, rows);
    for (auto id : {"long", "left", "right"}) assert(page(anchor(scene, id), chapter.height) == 0);
    const auto boundary = anchor(scene, "right").x;
    assert(boundary > anchor(scene, "left").x);
    // The final glyph in the first cell is physically on a *later* page
    // than the first glyph in the next cell. Copy must follow DOM order.
    SceneTextIndex index(scene);
    const auto hits = index.find_text("青赤");
    assert(hits.size() == 1);
    const auto range = hits.front();
    assert(index.selected_text(range.start, range.end) == "青赤");
    std::set<unsigned> left_pages, right_pages;
    for (const auto& c : scene.commands) {
        if (c.text_node == range.start.node) {
            assert(right(c.box) <= boundary + epsilon);
            left_pages.insert(page(c.box, chapter.height));
        } else if (c.text_node == range.end.node) {
            assert(c.box.x >= boundary - epsilon);
            right_pages.insert(page(c.box, chapter.height));
        }
    }
    assert(left_pages == rows && right_pages.size() >= 2 && right_pages.size() < left_pages.size());
    assert(*right_pages.rbegin() + 1 == right_pages.size());
    const auto selection = index.selection_geometry(range.start, range.end);
    assert(selection.size() == 2);
    assert(page(selection.front().bounds, chapter.height) == 0 && selection.front().bounds.x >= boundary);
    assert(page(selection.back().bounds, chapter.height) == pages - 1 &&
           right(selection.back().bounds) <= boundary + epsilon);
    const auto first_page = index.selection_geometry(range.start, range.end, 0, chapter.height);
    assert(first_page.size() == 1 && first_page.front() == selection.front());
    const auto quote = index.capture_selector(range);
    assert(quote && quote->exact == "青赤");

    Host host;
    PageOptions continuous;
    continuous.continuous = true;
    auto wider = chapter;
    wider.width += 64;
    const auto scroll = wider.open(host, continuous).finish();
    content(scroll, wider.width, scroll.height, expected);
    check_headers(scroll, scroll.height, {0});
    const auto resolved = SceneTextIndex(scroll).resolve_selector(*quote);
    assert(resolved && resolved->range == range);

    // Roll back a complete but unpublished page, then restore the split
    // row with new host font handles, including already repeated headers.
    Host interrupted;
    bool cancel = true;
    PageOptions options;
    options.stage_ready = [&](LayoutStage stage) {
        if (cancel && stage == LayoutStage::PreviewLayoutFrontier) throw Cancel{};
    };
    auto cursor = chapter.open(interrupted, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.pages_emitted() && cursor.scene().commands.empty() && cursor.scene().anchors.empty());
    cancel = false;
    assert(cursor.next() && cursor.next() && !cursor.done());
    const auto checkpoint = cursor.checkpoint(revision);
    Host fresh;
    fresh.id = 500;
    auto restored = chapter.open(fresh);
    fresh.remaining = 0;
    throws<Cancel>([&] { restored.restore(checkpoint, revision); });
    assert(!restored.pages_emitted() && restored.scene().commands.empty() && restored.scene().anchors.empty());
    fresh.remaining = -1;
    restored.restore(checkpoint, revision);
    const auto final = restored.finish();
    content(final, chapter.width, chapter.height, expected);
    for (const auto& c : final.commands) if (c.kind == CommandKind::Text) assert(c.font > 500);
}

void continuation_integrity(const FontResolver& fonts, ParagraphStrategy strategy) {
    // A second, already started table follows a *complete* table. Resetting
    // the second cursor to its origin must not re-paint its confirmed rows.
    std::string long_cell;
    for (int i = 0; i < 12; ++i) long_cell += "海辺の駅から";
    Chapter chapter{fonts, strategy, "<table><tr><td>P</td></tr></table>"
        "<table id='log'>" + heading + "<tbody><tr><td>A</td><td>B</td></tr>"
        "<tr style='break-before:page'><td>" + long_cell + "</td><td>R</td></tr>"
        "<tr><td>C</td><td>D</td></tr></tbody></table>", 82};
    Host host;
    auto cursor = chapter.open(host);
    assert(cursor.next() && cursor.next() && !cursor.done());
    const auto saved = cursor.checkpoint(revision);
    detail::CheckpointReader reader{saved};
    reader.word(); // magic
    reader.wide(); // input fingerprint
    const auto pages = reader.word(), block = reader.word(), first = reader.word();
    reader.word(); // shaping work
    const auto measures = reader.word();
    assert(pages == 2 && block == 1 && !first && !measures);
    const auto position = saved.size() - reader.data.size();
    const auto row = reader.word(), part = reader.word();
    const auto opening = reader.number();
    assert(row == 2 && part == 1 && !opening);
    const auto original = serialize_scene(cursor.scene());
    Host fresh;
    auto resumed = chapter.open(fresh);
    const auto reject = [&](std::uint32_t r, std::uint32_t p, const std::vector<std::uint8_t>& scene) {
        detail::CheckpointWriter changed;
        changed.data.assign(saved.begin(), saved.begin() + position);
        changed.word(r);
        changed.word(p);
        changed.number(opening);
        changed.data.insert(changed.data.end(), scene.begin(), scene.end());
        changed.wide(detail::checksum(changed.data));
        throws<std::invalid_argument>([&] { resumed.restore(changed.data, revision); });
        assert(!resumed.pages_emitted() && resumed.scene().commands.empty() && resumed.scene().anchors.empty());
    };
    reject(row + 1, 0, original);
    reject(row - 1, 0, original);
    reject(row, part + 1, original);
    reject(row, part - 1, original);
    reject(UINT32_MAX, 0, original);
    reject(row, UINT32_MAX, original);
    reject(0, 0, original);

    // A valid left-cell extent cannot stand in for a missing right cell.
    auto missing = deserialize_scene(original);
    assert(std::erase_if(missing.commands, [](const auto& c) { return c.text == "R"; }) == 1);
    // Keep the final column structurally valid. Restore must still reject
    // the missing source range independently of fragment validation.
    --missing.column_fragments.back().command_end;
    reject(row, part, serialize_scene(missing));
    auto duplicate = deserialize_scene(original);
    auto item = std::find_if(duplicate.commands.begin(), duplicate.commands.end(),
                             [](const auto& c) { return c.text.starts_with("海"); });
    assert(item != duplicate.commands.end());
    auto copy = *item;
    duplicate.commands.insert(item, copy);
    ++duplicate.column_fragments.back().command_end;
    reject(row, part, serialize_scene(duplicate));
    resumed.restore(saved, revision);
    assert(resumed.checkpoint(revision) == saved);
    assert(serialize_scene(resumed.finish()) == serialize_scene(cursor.finish()));
}

void spans_and_styles(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter sample{fonts, strategy, "<table><tbody>"
        "<tr><td id='north' rowspan='2' style='background:#e0f2df;color:#123456;padding:3px;"
        "vertical-align:bottom;text-align:right;border:1px solid #314159'>North</td>"
        "<td id='east'>East</td><td id='west'>West</td></tr>"
        "<tr><td id='both' colspan='2'>South</td></tr>"
        "<tr><td>One</td></tr><tr><td>X</td><td>Y</td><td>Z</td></tr>"
        "</tbody></table>", 180, 252};
    const auto scene = sample.verify("NorthEastWestSouthOneXYZ");
    const auto& north = word(scene, "North");
    const auto& east = word(scene, "East").box;
    const auto& west = word(scene, "West").box;
    const auto& south = word(scene, "South").box;
    const auto& both = anchor(scene, "both");
    assert(north.color == 0xff123456 && north.box.x > anchor(scene, "north").x + 4);
    assert(north.box.y > east.y && right(north.box) <= east.x && right(east) <= west.x);
    assert(south.y >= bottom(east) && south.x == east.x && right(both) >= right(west));
    assert(word(scene, "One").box.y >= bottom(south));
    for (auto color : {0xffe0f2dfu, 0xff314159u})
        assert(std::any_of(scene.commands.begin(), scene.commands.end(), [=](const auto& c) {
            return c.kind == CommandKind::Fill && c.color == color && c.box.width > 0 && c.box.height > 0;
        }));

    Chapter crossing{fonts, strategy, "<table><tr><td rowspan='5' id='span'>N</td><td colspan='2'>One</td></tr>"
        "<tr><td>A</td><td>B</td></tr><tr><td>C</td><td>D</td></tr>"
        "<tr><td colspan='2'>Four</td></tr><tr><td>E</td><td>F</td></tr></table>", 64};
    const auto parts = crossing.verify("NOneABCDFourEF");
    const auto& occupied = anchor(parts, "span");
    const auto& last = word(parts, "E").box;
    assert(page(last, crossing.height) > page(occupied, crossing.height));
    assert(last.x >= right(occupied) - epsilon && right(last) <= word(parts, "F").box.x);
    assert(word(parts, "Four").box.x == last.x);

    // A rowspan may have more alignment space above its first glyph than
    // fits in one fragment. Its anchor still belongs to the opening row.
    std::string tall;
    for (int i = 0; i < 10; ++i) tall += "海辺の駅から";
    for (int span : {1, 2}) {
        for (const std::string align : {"middle", "bottom"}) {
            Chapter aligned{fonts, strategy, "<table><tr><td>" + tall +
                "</td><td id='aligned' rowspan='" + std::to_string(span) +
                "' style='vertical-align:" + align + "'>X</td></tr>"
                "<tr><td>B</td></tr></table>", 62};
            const auto spread = aligned.verify(tall + "XB");
            const auto& x = word(spread, "X").box;
            const auto& b = word(spread, "B").box;
            assert(page(anchor(spread, "aligned"), aligned.height) == 0);
            assert(x.x > right(b));
            float last = 0;
            for (const auto& cmd : spread.commands)
                if (cmd.kind == CommandKind::Text && cmd.text != "X" && cmd.text != "B")
                    last = std::max(last, cmd.box.y);
            const auto end = span == 1 ? last : b.y;
            if (align == "bottom") assert(x.y == end);
            else assert(page(x, aligned.height) > 0 && bottom(x) <= end);
        }
    }
}

void column_groups(const FontResolver& fonts, ParagraphStrategy strategy) {
    // rowspan=0 extends to the end of its own tbody, not the next group.
    // A collapsed shared border must paint once, with the winning style.
    Chapter sample{fonts, strategy, "<table style='width:80%;margin:auto;border-collapse:collapse'>"
        "<caption id='title'>Map</caption><colgroup><col style='width:25%'/><col/></colgroup>"
        "<tbody><tr><td id='narrow' rowspan='0'>A</td><td id='wide'>B</td></tr>"
        "<tr><td>C</td></tr></tbody><tbody style='break-before:page'>"
        "<tr><td style='border-right:1px solid #abc123'>D</td>"
        "<td style='border-left:3px solid #def123'>E</td></tr>"
        "</tbody><tfoot><tr><td colspan='2'>End</td></tr></tfoot></table>", 120, 240};
    const auto scene = sample.verify("MapABCDEEnd");
    const auto& narrow = anchor(scene, "narrow");
    const auto& wide = anchor(scene, "wide");
    assert(narrow.x > 0 && std::abs(narrow.x + right(wide) - sample.width) < epsilon);
    // The 3px border stands on the line between the columns.
    assert(std::abs(3 * (narrow.width - 1.5f) - (wide.width + 1.5f)) < epsilon && right(narrow) == wide.x);
    assert(bottom(anchor(scene, "title")) <= narrow.y);
    assert(word(scene, "C").box.x == wide.x && page(word(scene, "C").box, sample.height) == 0);
    assert(word(scene, "D").box.x == narrow.x && page(word(scene, "D").box, sample.height) == 1);
    assert(word(scene, "End").box.y >= bottom(word(scene, "E").box));
    unsigned rules = 0;
    for (const auto& c : scene.commands) if (c.kind == CommandKind::Fill) {
        assert(c.color != 0xffabc123);
        if (c.color == 0xffdef123) {
            ++rules;
            assert(c.box.width == 3 && c.box.height >= word(scene, "D").box.height);
        }
    }
    assert(rules == 1);

    // `hidden` keeps every other border away; a column has a color and
    // borders of its own.
    Chapter columned{fonts, strategy, "<table style='border-collapse:collapse'><colgroup><col style='background:#abc123;"
        "border-left:5px solid #123abc'/><col/></colgroup><tr><td style='border-right:hidden'>A</td>"
        "<td style='border-left:9px solid #def123;background:#fff'>B</td></tr></table>", 120, 240};
    const auto decorated = columned.verify("AB");
    assert(decorated.warnings.empty());
    std::size_t colored = 0, edged = 0;
    for (const auto& c : decorated.commands) if (c.kind == CommandKind::Fill) {
        assert(c.color != 0xffdef123);
        colored += c.color == 0xffabc123;
        edged += c.color == 0xff123abc && c.box.width == 5;
    }
    assert(colored == 1 && edged == 1);

    // Translucent collapsed borders lie over each other in all six joints.
    Chapter translucent{fonts, strategy, "<table style='border-collapse:collapse'><tr>"
        "<td style='border:4px solid rgba(255,0,0,.5)'>A</td><td style='border:4px solid rgba(255,0,0,.5)'>B</td>"
        "</tr></table>", 120, 240};
    const auto glass = translucent.verify("AB");
    std::vector<decltype(Command::box)> lines;
    for (const auto& c : glass.commands) if (c.kind == CommandKind::Fill) lines.push_back(c.box);
    std::size_t joints = 0;
    for (const auto& v : lines) for (const auto& h : lines)
        if (v.width == 4 && h.height == 4 && h.width > 4)
            joints += std::min(right(v), right(h)) - std::max(v.x, h.x) > epsilon &&
                      std::min(bottom(v), bottom(h)) - std::max(v.y, h.y) > epsilon;
    assert(joints >= 6);

    // A table in a cell keeps its margins and its place between them, and
    // its lengths while they fit. Its percentage is of the cell.
    Chapter nested{fonts, strategy, "<table><tr><td>"
        "<table style='width:80px;margin:0 auto'><tr><td id='middle'>A</td></tr></table>"
        "<table style='width:50%;margin-left:30px'><tr><td id='half'>B</td></tr></table>"
        "<table style='width:auto;table-layout:auto'><tr><td id='kept' style='width:40px'>C</td><td>D</td></tr></table>"
        "</td></tr></table>", 200, 240};
    const auto inner = nested.verify("ABCD");
    assert(std::abs(anchor(inner, "middle").x - 80) < epsilon && std::abs(anchor(inner, "middle").width - 80) < epsilon);
    assert(std::abs(anchor(inner, "half").x - 30) < epsilon && std::abs(anchor(inner, "half").width - 120) < epsilon);
    assert(std::abs(anchor(inner, "kept").width - 40) < epsilon);

    // A long identifier where words may break wraps at graphemes and does not
    // starve the adjacent one-glyph column.
    const std::string identifier(40, 'W');
    Chapter automatic{fonts, strategy, "<table style='table-layout:auto;word-break:break-all'><tr><td>" + identifier +
        "</td><td id='unit'>海</td></tr></table>", 62};
    const auto wrapped = automatic.verify(identifier + "海");
    const auto& unit = anchor(wrapped, "unit");
    assert(unit.width >= word(wrapped, "海").box.width);
    for (const auto& c : wrapped.commands)
        if (c.kind == CommandKind::Text && c.text != "海") assert(right(c.box) <= unit.x + epsilon);

    // Anywhere else the word stays whole and the table is panned.
    automatic.body = "<table style='table-layout:auto'><tr><td>" + identifier + "</td><td id='unit'>海</td></tr></table>";
    Host host;
    const auto panned = automatic.open(host).finish();
    assert(panned.warnings.empty() && panned.horizontal_scroll_regions.size() == 1);
    const auto& region = panned.horizontal_scroll_regions.front();
    assert(region.viewport.width == automatic.width && region.content_width > automatic.width);
    assert(std::abs(right(anchor(panned, "unit")) - region.content_width) < epsilon);
    for (const auto& c : panned.commands) if (c.kind == CommandKind::Text) assert(c.scroll_region == region.id);
    assert(serialize_scene(deserialize_scene(serialize_scene(panned))) == serialize_scene(panned));
}

void incremental_rows(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<table>" + heading + "<tbody>", 60};
    for (unsigned i = 0; i < 100; ++i) chapter.body += "<tr><td>A</td><td>B</td></tr>";
    chapter.body += "</tbody></table>";
    Host host;
    std::set<std::size_t> planned;
    PageOptions options;
    options.paragraph_ready = [&](std::size_t index, const ParagraphStats&) { planned.insert(index); };
    auto cursor = chapter.open(host, options);
    assert(planned.empty());
    assert(cursor.next() && !cursor.done());
    // Fixed columns have no dependency on unrelated text in later rows.
    assert(planned.size() == 6);
    assert(cursor.next() && planned.size() == 10);
    const auto scene = cursor.finish();
    assert(planned.size() == 202);
    assert(std::count_if(scene.commands.begin(), scene.commands.end(), [](const auto& cmd) {
        return cmd.text_node && cmd.text == "A";
    }) == 100);
}

void balanced_tracks(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<table style='table-layout:auto'>" + heading + "<tbody>", 240, 480};
    chapter.width = 260;  // wide enough for both words in each column
    std::string text = "KeyTide";
    for (unsigned i = 0; i < 10; ++i) {
        chapter.body += "<tr><td>A</td><td>B</td></tr>";
        text += "AB";
    }
    chapter.body += "</tbody></table>";
    PageOptions options;
    options.columns = ColumnOptions{.count = 2, .gap = 20, .fill = ColumnFill::BalanceAll};
    std::map<std::size_t, unsigned> visits;
    options.paragraph_ready = [&](std::size_t n, const ParagraphStats&) { ++visits[n]; };
    Host host;
    auto cursor = chapter.open(host, options);
    const auto scene = cursor.finish();
    content(scene, chapter.width, chapter.height, text);
    assert(scene.column_fragments.size() == 2 && scene.height == chapter.height);
    // Each half gets the header and five rows. Changing the column height
    // must not require shaping the header or measuring intrinsic widths again.
    for (const auto& part : scene.column_fragments) assert(part.used == 120);
    assert(visits.size() == 22 && visits[0] == 1 && visits[1] == 1);
    assert(std::count_if(scene.commands.begin(), scene.commands.end(),
        [](const auto& c) { return !c.text_node && c.text == "Key"; }) == 1);

    // An oversized row may use a shorter opening on a trial. Reuse the
    // lines but split them again, without leaking the old five-line cut.
    chapter.body = "<table>" + heading + "<tbody><tr><td colspan='2'>"
        "A<br/>B<br/>C<br/>D<br/>E<br/>F<br/>G</td></tr></tbody></table>";
    chapter.height = 120;
    Host split;
    visits.clear();
    const auto long_row = chapter.open(split, options).finish();
    content(long_row, chapter.width, chapter.height, "KeyTideABCDEFG");
    assert(long_row.column_fragments.size() == 2 && long_row.column_fragments[0].used == 100 &&
           long_row.column_fragments[1].used == 80 && visits.at(2) == 1);

    // The first forced row starts the next column. A page break skips
    // the following column and remains stable across a cold restore.
    chapter.body = "<table>" + heading + "<tbody><tr><td>A</td><td>B</td></tr>"
        "<tr style='break-before:column'><td>C</td><td>D</td></tr>"
        "<tr style='break-before:page'><td>E</td><td>F</td></tr></tbody></table>";
    options.columns->count = 3;
    Host a, b;
    auto origin = chapter.open(a, options), replay = chapter.open(b, options);
    assert(origin.next() && !origin.done() && origin.scene().column_fragments.size() == 2);
    replay.restore(origin.checkpoint(revision), revision);
    const auto result = origin.finish();
    assert(serialize_scene(result) == serialize_scene(replay.finish()));
    content(result, chapter.width, chapter.height, "KeyTideABCDEF");
    assert(word(result, "A").box.x < word(result, "C").box.x);
    assert(word(result, "E").box.y >= chapter.height);
}

void page_edges(const FontResolver& fonts, ParagraphStrategy strategy) {
    // A repeated heading would consume the only available line. Do not
    // strand the body or manufacture a succession of header-only pages.
    Chapter single{fonts, strategy, "<table id='log'>" + heading +
        "<tbody><tr><td>A</td><td>B</td></tr><tr><td>C</td><td>D</td></tr></tbody></table>", 24};
    const auto scene = single.verify("KeyTideABCD");
    assert(scene.height == 3 * single.height);
    check_headers(scene, single.height, {0});
    assert(page(word(scene, "A").box, single.height) == 1);
    assert(page(word(scene, "C").box, single.height) == 2);
    Chapter after_row{fonts, strategy, "<table><tr style='break-after:page'><td>A</td></tr>"
        "</table><p>B</p>", 80};
    const auto edge = after_row.verify("AB");
    assert(page(word(edge, "B").box, 80) == 1);
    Chapter opening{fonts, strategy, "<p>Before</p><table><tr><td>A<br>B<br>C<br>D<br>E<br>F<br>G"
        "</td><td style='vertical-align:bottom'>X<br>Y<br>Z<br>W</td></tr></table>", 62};
    const auto fragmented = opening.verify("BeforeABCDEFGXYZW");
    assert(page(word(fragmented, "A").box, 62) == 0 && page(word(fragmented, "B").box, 62) == 0);
    assert(word(fragmented, "X").box.y == word(fragmented, "D").box.y);
    assert(word(fragmented, "W").box.y == word(fragmented, "G").box.y);
    Chapter forced{fonts, strategy, "<p>Before</p><table style='break-before:page;break-after:page'>"
        "<tr><td>Mid</td></tr></table><p>After</p>", 120};
    const auto split = forced.verify("BeforeMidAfter");
    assert(page(word(split, "Before").box, forced.height) == 0);
    assert(page(word(split, "Mid").box, forced.height) == 1);
    assert(page(word(split, "After").box, forced.height) == 2);

    // A table caption is not useful on its own at the end of the page.
    // The author can still opt out of the default keep.
    for (bool automatic : {false, true}) {
        const std::string rule = automatic ? "break-after:auto" : "";
        Chapter caption{fonts, strategy, "<p>Start<br/>Next</p><table><caption style='margin:0;"
            "padding:0;font:16px/20px serif;" + rule +
            "'>Map</caption><tr><td>Cell</td></tr></table>", 60};
        const auto labeled = caption.verify("StartNextMapCell");
        assert(page(word(labeled, "Map").box, 60) == (automatic ? 0 : 1));
        assert(page(word(labeled, "Cell").box, 60) == 1);
    }
    Chapter after_table{fonts, strategy, "<p>Start</p><table style='break-after:avoid'>"
        "<tr><td>First</td></tr><tr><td>Last</td></tr></table><p>End</p>", 60};
    const auto kept = after_table.verify("StartFirstLastEnd");
    assert(page(word(kept, "First").box, 60) == 1 && page(word(kept, "End").box, 60) == 1);

    // Very large author minimum heights must not generate blank continuation
    // pages. A viewport that cannot hold one line must fail without publishing.
    Chapter tall{fonts, strategy, "<table><tr style='height:100000px'><td>Tall</td></tr>"
        "<tr><td>Next</td></tr></table>", 60};
    const auto bounded = tall.verify("TallNext");
    assert(bounded.height <= 2 * tall.height);
    Chapter tiny{fonts, strategy, "<table><tr><td>A</td></tr></table>", 12};
    Host host;
    auto cursor = tiny.open(host);
    throws<std::length_error>([&] { cursor.next(); });
    assert(!cursor.pages_emitted() && cursor.scene().commands.empty());
}

void vertical_tables(const FontResolver& fonts, ParagraphStrategy strategy) {
    const std::string body =
        "<p id='pre'>序</p>"
        "<table id='log'>"
        "<caption id='cap'>表題</caption>"
        "<thead><tr id='labels'><th id='key'><a href='#pre'>Key</a></th><th>Tide</th></tr></thead>"
        "<tbody>"
        "<tr><td id='band' colspan='2'>朝</td></tr>"
        "<tr><td id='span' rowspan='2'><span style='text-combine-upright:all'>12</span></td><td id='r1'>一</td></tr>"
        "<tr><td id='r2'><a id='ref' href='#post'>二</a></td></tr>"
        "<tr><td id='long' style='vertical-align:bottom'>三</td>"
        "<td>甲<br/>乙<br/>丙<br/>丁<br/>戊<br/>己<br/>庚<br/>辛</td></tr>"
        "<tr><td><ruby>海<rt>うみ</rt></ruby></td><td id='endcell'>終</td></tr>"
        "</tbody></table><p id='post'>尾</p>";
    const std::string expected = "序表題KeyTide朝12一二三甲乙丙丁戊己庚辛海うみ終尾";
    const auto build_source = [&](const std::string& extra_css) {
        return "<html lang='ja'><style>"
            "body,p,table,caption,thead,tbody,tr,th,td{margin:0;padding:0;border:0;font:16px/20px serif;"
            "orphans:1;widows:1;text-align:left;vertical-align:top}"
            "table{border-spacing:0;width:auto;height:100%;table-layout:fixed}"
            + extra_css + "</style><body>" + body + "</body></html>";
    };

    // Capture a quote in horizontal mode, then restore it across vertical-rl, vertical-lr,
    // balanced two-column vertical and continuous vertical layouts.
    TextQuoteSelector quote;
    {
        Host host;
        PageOptions opt;
        opt.paragraph = strategy;
        opt.writing_mode = WritingMode::HorizontalTb;
        PageCursor cursor(build_source("table{width:100%;height:auto}"), "vtable.xhtml", 220, 220,
                          host, fonts, opt);
        const auto ref = cursor.finish();
        SceneTextIndex idx(ref);
        const auto hits = idx.find_text("戊");
        assert(hits.size() == 1);
        const auto captured = idx.capture_selector(hits.front());
        assert(captured && captured->exact == "戊");
        quote = *captured;
    }

    for (auto mode : {WritingMode::VerticalRl, WritingMode::VerticalLr}) {
        const bool rl = mode == WritingMode::VerticalRl;
        const std::string wm = rl ? "vertical-rl" : "vertical-lr";
        const auto run_paged = [&](float width, float height, std::size_t cols) {
            PageOptions opt;
            opt.paragraph = strategy;
            opt.writing_mode = mode;
            if (cols > 1) {
                ColumnOptions fc;
                fc.count = cols;
                fc.gap = 12.f;
                fc.fill = ColumnFill::Balance;
                opt.columns = fc;
            }
            const auto source = build_source("body{writing-mode:" + wm + "}");
            Host host;
            PageCursor cursor(source, "vtable.xhtml", width, height, host, fonts, opt);
            std::vector<std::vector<std::uint8_t>> snapshots;
            while (cursor.next()) {
                assert(cursor.pages_emitted() <= 32);
                if (!cursor.done()) snapshots.push_back(cursor.checkpoint(revision));
            }
            assert(cursor.done() && !snapshots.empty());
            const auto& scene = cursor.scene();
            content(scene, width, height, expected);
            const auto reference = serialize_scene(scene);
            auto replay = deserialize_scene(reference);
            assert(serialize_scene(replay) == reference);
            content(replay, width, height, expected);
            for (std::size_t i = 0; i < snapshots.size(); ++i) {
                Host fresh;
                PageCursor resumed(source, "vtable.xhtml", width, height, fresh, fonts, opt);
                resumed.restore(snapshots[i], revision);
                assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == snapshots[i]);
                fresh.remaining = 0;
                throws<Cancel>([&] { resumed.next(); });
                assert(resumed.pages_emitted() == i + 1);
                fresh.remaining = -1;
                assert(serialize_scene(resumed.finish()) == reference);
            }
            return replay;
        };

        // Single-column paginated: forces repeated headers, split long row and cold resumes.
        const auto paged = run_paged(100, 180, 1);
        const auto pages_count = static_cast<unsigned>(paged.height / 180);
        assert(pages_count >= 3);
        const auto first_table_page = page(anchor(paged, "log"), 180);
        // Header repeats on subsequent table pages with text_node == 0, and links do NOT duplicate.
        unsigned key_draws = 0, key_source = 0;
        for (const auto& c : paged.commands) if (c.kind == CommandKind::Text && c.text == "Key") {
            ++key_draws;
            if (c.text_node) ++key_source;
        }
        assert(key_draws >= 3 && key_source == 1);
        assert(paged.links.size() == 2);
        const auto& cell_link = paged.links[1];
        assert(cell_link.href == "#post");
        const auto& two = word(paged, "二").box;
        assert(cell_link.bounds.x <= two.x + epsilon &&
               right(cell_link.bounds) + epsilon >= right(two) &&
               cell_link.bounds.y <= two.y + epsilon &&
               bottom(cell_link.bounds) + epsilon >= bottom(two));
        // Span anchor merges across both rows on the same page in both vertical directions.
        const auto& span = anchor(paged, "span");
        const auto& r1 = anchor(paged, "r1");
        const auto& r2 = anchor(paged, "r2");
        if (page(r1, 180) == page(r2, 180)) {
            assert(std::abs(span.x - std::min(r1.x, r2.x)) < epsilon);
            assert(std::abs(right(span) - std::max(right(r1), right(r2))) < epsilon);
        }
        // Vertical-align:bottom aligns '三' to the block-end of its split row (same X as '辛').
        assert(std::abs(word(paged, "三").box.x - word(paged, "辛").box.x) < epsilon);
        assert(page(word(paged, "三").box, 180) == page(word(paged, "辛").box, 180));
        // Opening prose -> caption -> header -> closing prose order respects vertical-rl / vertical-lr.
        assert(first_table_page == page(anchor(paged, "cap"), 180));
        if (rl) {
            assert(right(anchor(paged, "log")) <= anchor(paged, "cap").x + epsilon);
            assert(right(anchor(paged, "cap")) <= anchor(paged, "pre").x + epsilon);
        } else {
            assert(anchor(paged, "log").x + epsilon >= right(anchor(paged, "cap")));
            assert(anchor(paged, "cap").x + epsilon >= right(anchor(paged, "pre")));
        }
        // Cross-writing-mode quote recovery lands on the exact same text.
        SceneTextIndex idx(paged);
        const auto resolved = resolve_text_quote(paged, quote);
        assert(resolved && idx.selected_text(resolved->range.start, resolved->range.end) == "戊");
        // Two-column balanced vertical table.
        const auto multi = run_paged(120, 320, 2);
        assert(!multi.column_fragments.empty() && multi.column_fragments.front().vertical);
        SceneTextIndex midx(multi);
        const auto mres = resolve_text_quote(multi, quote);
        assert(mres && midx.selected_text(mres->range.start, mres->range.end) == "戊");

        // Continuous vertical mode grows scene.width horizontally with no repeated headers.
        Host host;
        PageOptions cont_opt;
        cont_opt.paragraph = strategy;
        cont_opt.writing_mode = mode;
        cont_opt.continuous = true;
        PageCursor cont_cursor(build_source("body{writing-mode:" + wm + "}"), "vtable.xhtml",
                               100, 180, host, fonts, cont_opt);
        const auto cont = cont_cursor.finish();
        assert(cont.width > 100 && cont.height == 180);
        content(cont, 100, 180, expected, true);
        unsigned cont_keys = 0;
        for (const auto& c : cont.commands) if (c.kind == CommandKind::Text && c.text == "Key") ++cont_keys;
        assert(cont_keys == 1);
        const auto& cpre = anchor(cont, "pre");
        const auto& cpost = anchor(cont, "post");
        assert(rl ? cpost.x < cpre.x : cpost.x > cpre.x);
        SceneTextIndex cidx(cont);
        const auto cres = resolve_text_quote(cont, quote);
        assert(cres && cidx.selected_text(cres->range.start, cres->range.end) == "戊");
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
    for (auto strategy : {ParagraphStrategy::Greedy, ParagraphStrategy::Optimized}) {
        repeated_headers(fonts, strategy);
        partial_row(fonts, strategy);
        continuation_integrity(fonts, strategy);
        spans_and_styles(fonts, strategy);
        column_groups(fonts, strategy);
        incremental_rows(fonts, strategy);
        balanced_tracks(fonts, strategy);
        page_edges(fonts, strategy);
        vertical_tables(fonts, strategy);
    }
}
