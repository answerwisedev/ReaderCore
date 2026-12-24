#if defined(NDEBUG)
#error "Footnote tests require assertions"
#endif
#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/html_pagination.h"
#include "book/core/html_scene_cache.h"
#include "../src/html_checkpoint.h" // wire primitives for checksummed negative fixtures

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
constexpr auto revision = "field-jp-notes-v1";
constexpr float epsilon = .001f;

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

float right(const Box& b) { return b.x + b.width; }
float bottom(const Box& b) { return b.y + b.height; }
unsigned page(const Box& b, float height) { return static_cast<unsigned>(b.y / height); }
bool contains(const Box& a, const Box& b) {
    return b.x >= a.x - epsilon && b.y >= a.y - epsilon &&
           right(b) <= right(a) + epsilon && bottom(b) <= bottom(a) + epsilon;
}

ElementAnchor anchor(const Scene& scene, const std::string& id) {
    assert(std::count_if(scene.anchors.begin(), scene.anchors.end(),
                         [&](const auto& a) { return a.id == id; }) == 1);
    const auto found = SceneInteractionIndex(scene).element_anchor(id);
    assert(found && found->bounds.width > 0 && found->bounds.height > 0);
    return *found;
}

TextRange find(const SceneTextIndex& index, const std::string& text) {
    const auto hits = index.find_text(text);
    assert(hits.size() == 1);
    const auto range = hits.front();
    assert(index.selected_text(range.start, range.end) == text);
    return range;
}

Box word(const Scene& scene, const std::string& text) {
    SceneTextIndex index(scene);
    const auto range = find(index, text);
    const auto boxes = index.selection_geometry(range.start, range.end);
    assert(boxes.size() == 1);
    return boxes.front().bounds;
}

void link(const Scene& scene, const std::string& label, const std::string& target, bool note) {
    const auto b = word(scene, label);
    SceneInteractionIndex index(scene);
    const auto hit = index.hit_test_link(b.x + b.width / 2, b.y + b.height / 2);
    assert(hit && hit->href == "#" + target && hit->footnote == note);
    const auto dest = index.element_anchor(target);
    assert(dest && dest->footnote == note);
}

// Fixtures contain no collapsing whitespace. A note can precede later body
// lines on screen even when its DOM address is at the end of the chapter.
void sources(const Scene& scene, float height, const std::string& expected) {
    assert(scene.warnings.empty() && scene.width > 0 && scene.height >= height);
    std::map<std::uint32_t, std::string> painted;
    std::vector<Box> ink;
    SceneTextIndex index(scene);
    const auto valid = [&](const Box& b) {
        assert(contains({0, 0, scene.width, scene.height}, b));
        assert(bottom(b) <= (page(b, height) + 1) * height + epsilon);
    };
    for (const auto& l : scene.links) valid(l.bounds);
    for (const auto& c : scene.commands) {
        valid(c.box);
        if (c.kind != CommandKind::Text) continue;
        assert(c.text_node && c.shaped_text && !c.shaped_text->runs.empty());
        auto& source = painted[c.text_node];
        assert(c.source_begin == source.size() && c.source_end == c.source_begin + c.text.size());
        source += c.text;
        const auto& b = c.box;
        assert(b.width > 0 && b.height > 0);
        for (const auto& other : ink)
            assert(right(other) <= b.x + epsilon || right(b) <= other.x + epsilon ||
                   bottom(other) <= b.y + epsilon || bottom(b) <= other.y + epsilon);
        ink.push_back(b);
        const auto hit = index.hit_test(b.x + b.width / 2, b.y + b.height / 2, 0);
        assert(hit && hit->anchor.node == c.text_node);
    }
    assert(!painted.empty());
    std::string decoded;
    for (const auto& [id, text] : painted) {
        const auto original = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                            [=](const auto& n) { return n.id == id; });
        assert(original != scene.text_nodes.end() && original->text == text);
        decoded += text;
    }
    assert(decoded == expected);
    const TextAnchor start{painted.begin()->first, 0};
    const TextAnchor end{painted.rbegin()->first, static_cast<std::uint32_t>(painted.rbegin()->second.size())};
    assert(index.selected_text(start, end) == expected && index.selected_text(end, start) == expected);
}

// Layout already painted the note into physical page slots. Replaying one of
// these scenes through the public compositor must not reserve its area again.
void composed(const Scene& scene, float height) {
    PaginationConfig config;
    config.viewport_height = height;
    const auto pages = paginate_continuous_scene(scene, config);
    assert(!pages.empty() && pages.size() * height == scene.height);
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const auto& p = pages[i];
        assert(!p.forced && !p.blank && p.source_top == i * height && p.source_bottom == (i + 1) * height);
        assert(p.footnotes.empty() && p.promoted_footnote_tail.empty() && !p.terminal_footnotes);
        const auto paint = compose_page(scene, p, config);
        assert(paint.fragments.size() == 1);
        const auto& f = paint.fragments.front();
        assert(f.kind == PageFragmentKind::Body && f.source.y == p.source_top &&
               f.source.height == height && f.destination.y == 0);
    }
}

struct Chapter {
    const FontResolver& fonts;
    ParagraphStrategy strategy;
    std::string body;
    float height = 160;
    float width = 224;

    PageCursor open(Host& host, PageOptions options = {}) const {
        options.paragraph = strategy;
        const auto input = "<html lang='ja' xmlns:epub='http://www.idpf.org/2007/ops'><head><style>"
            "body,p,aside{margin:0;padding:0;font:16px/20px serif;orphans:1;widows:1}"
            "aside,aside p{font:14px/18px serif;color:#35483f}"
            "</style></head><body>" + body + "</body></html>";
        return PageCursor(input, "notes.xhtml", width, height, host, fonts, options);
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
        const auto reference = serialize_scene(cursor.scene());
        const auto cached = deserialize_scene(reference);
        assert(cached.footnotes_in_flow && serialize_scene(cached) == reference);
        sources(cached, height, expected);
        composed(cached, height);
        Host streaming;
        PageStream pages(open(streaming));
        std::size_t seen = 0, targets = 0, links = 0;
        while (pages.next()) {
            const auto& slot = pages.page();
            assert(slot.footnotes_in_flow && slot.height == height);
            const auto y = height * (pages.pages_emitted() - 1);
            for (const auto& cmd : slot.commands) {
                const auto& ref = cached.commands.at(seen++);
                assert(cmd.kind == ref.kind && cmd.text_node == ref.text_node && cmd.text == ref.text);
                assert(std::abs(cmd.box.y + y - ref.box.y) <= epsilon && cmd.box.x == ref.box.x);
            }
            for (const auto& a : slot.anchors) assert(a.id == cached.anchors.at(targets++).id);
            for (const auto& l : slot.links) assert(l.href == cached.links.at(links++).href);
        }
        assert(seen == cached.commands.size() && targets == cached.anchors.size() && links == cached.links.size());
        // Re-open the same document for *each* saved frontier, including
        // frontiers beyond the final body paragraph with only a pending note.
        for (std::size_t i = 0; i < snapshots.size(); ++i) {
            Host fresh;
            auto restored = open(fresh);
            const auto& data = snapshots[i];
            throws<std::invalid_argument>([&] { restored.restore(data, "other-fonts"); });
            fresh.cancel = true;
            throws<Cancel>([&] { restored.restore(data, revision); });
            assert(!restored.pages_emitted() && restored.scene().anchors.empty() &&
                   restored.scene().links.empty() && restored.scene().commands.empty());
            fresh.cancel = false;
            restored.restore(data, revision);
            assert(restored.pages_emitted() == i + 1 && restored.checkpoint(revision) == data);
            fresh.cancel = true;
            throws<Cancel>([&] { restored.next(); });
            assert(restored.checkpoint(revision) == data);
            fresh.cancel = false;
            assert(serialize_scene(restored.finish()) == reference);
        }
        return cached;
    }

    Scene scroll(const std::string& expected) const {
        PageOptions options;
        options.continuous = true;
        Host host;
        const auto scene = open(host, options).finish();
        assert(!scene.footnotes_in_flow);
        sources(scene, scene.height, expected);
        return scene;
    }
};

const std::string call = "<a id='r' href='#n' epub:type='noteref'>[1]</a>";
const std::string back = "<a href='#r'>Back</a>";

void local_note(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<p>Call" + call + "End</p><p>After</p>"
        "<aside id='n' epub:type='footnote'>Echo" + back + "</aside><p>Post</p>"};
    const auto expected = "Call[1]EndAfterEchoBackPost";
    const auto paged = chapter.verify(expected);
    assert(SceneTextIndex(paged).find_text("orphans").empty());
    const auto scroll = chapter.scroll(expected);
    for (const auto* scene : {&paged, &scroll}) {
        link(*scene, "[1]", "n", true);
        link(*scene, "Back", "r", false);
        const auto note = anchor(*scene, "n");
        assert(note.footnote && note.footnote_text.find("Echo") != std::string::npos);
        assert(contains(note.bounds, word(*scene, "Echo")));
        assert(contains(anchor(*scene, "r").bounds, word(*scene, "[1]")));
        const auto end = word(*scene, "End");
        assert(!SceneInteractionIndex(*scene).hit_test_link(end.x + end.width / 2, end.y + end.height / 2));
    }
    assert(paged.height == chapter.height);
    const auto note = word(paged, "Echo");
    assert(bottom(word(paged, "Post")) < note.y && paged.height - bottom(note) < note.height);
    assert(bottom(word(scroll, "After")) <= word(scroll, "Echo").y);
    assert(bottom(word(scroll, "Back")) <= word(scroll, "Post").y);
    // The final two words are neighbours only in logical order.
    SceneTextIndex index(paged);
    const auto saved = index.capture_selector(find(index, "BackPost"));
    assert(saved && saved->exact == "BackPost");
    const auto resolved = SceneTextIndex(scroll).resolve_selector(*saved);
    assert(resolved && resolved->range == find(index, "BackPost"));
}

void shared_targets(const FontResolver& fonts, ParagraphStrategy strategy) {
    // The notes are declared in reverse order. Paint in citation order on
    // the first page and retain source order for selections across the two.
    Chapter chapter{fonts, strategy, "<p>" + call +
        "<a id='again' role='doc-noteref' href='#n'>[2]</a>"
        "<a id='r3' role='doc-noteref' href='#m'>[3]</a></p>"
        "<p style='break-before:page'><a role='doc-noteref' href='#n'>[4]</a></p>"
        "<aside id='m' role='doc-footnote'><p>Sea</p><p>Wind</p></aside>"
        "<aside id='n' role='doc-footnote'>River</aside>"};
    const auto scene = chapter.verify("[1][2][3][4]SeaWindRiver");
    for (auto label : {"[1]", "[2]", "[4]"}) link(scene, label, "n", true);
    link(scene, "[3]", "m", true);
    assert(scene.height == 2 * chapter.height && page(word(scene, "[4]"), chapter.height) == 1);
    const auto first = anchor(scene, "n"), second = anchor(scene, "m");
    assert(first.footnote_text == "River" && second.footnote_text.find("Sea") != std::string::npos &&
           second.footnote_text.find("Wind") != std::string::npos);
    assert(page(first.bounds, chapter.height) == 0 && page(second.bounds, chapter.height) == 0);
    assert(contains(first.bounds, word(scene, "River")) && contains(second.bounds, word(scene, "Sea")));
    assert(bottom(word(scene, "River")) <= word(scene, "Sea").y);
    assert(bottom(word(scene, "Sea")) <= word(scene, "Wind").y);
    assert(bottom(word(scene, "Wind")) <= chapter.height);
}

void ordinary_link(const FontResolver& fonts, ParagraphStrategy strategy) {
    // A plain link to a semantic note does not request promotion. The
    // following typed link is the only one that reserves space on this page.
    Chapter chapter{fonts, strategy, "<p><a href='#aside'>Jump</a></p>"
        "<aside id='aside' role='doc-footnote'>Context</aside>"
        "<p>Here<a id='r' epub:type='noteref' href='#n'><span>[1]</span></a></p>"
        "<aside id='n' epub:type='footnote'>Moon</aside>"};
    const auto scene = chapter.verify("JumpContextHere[1]Moon");
    const auto jump = word(scene, "Jump");
    const auto hit = SceneInteractionIndex(scene).hit_test_link(jump.x + jump.width / 2, jump.y + jump.height / 2);
    assert(hit && hit->href == "#aside" && !hit->footnote);
    assert(contains(anchor(scene, "aside").bounds, word(scene, "Context")));
    assert(bottom(jump) <= word(scene, "Context").y && bottom(word(scene, "Context")) <= word(scene, "Here").y);
    link(scene, "[1]", "n", true);
    assert(bottom(word(scene, "Here")) < word(scene, "Moon").y);
}

void completed_note(const FontResolver& fonts, ParagraphStrategy strategy) {
    // The separator is the last byte of the preceding DOM node but is NOT
    // trailing line whitespace. The rendered note is complete before Next.
    Chapter chapter{fonts, strategy, "<p>Call" + call + "</p>"
        "<p style='break-before:page'>Next</p><aside id='n' epub:type='footnote'>Note " +
        back + "</aside>"};
    const auto scene = chapter.verify("Call[1]NextNote Back");
    assert(page(word(scene, "Next"), chapter.height) == 1);
    assert(page(word(scene, "Note Back"), chapter.height) == 0);
    link(scene, "Back", "r", false);
}

void continuation_integrity(const FontResolver& fonts, ParagraphStrategy strategy) {
    // Both notes have unconsumed lines. A valid checksum is insufficient
    // if the per-note boundaries or the original citation order disagree.
    std::string first, second;
    for (int i = 0; i < 10; ++i) {
        first += "<p>Sea</p>";
        second += "<p>Land</p>";
    }
    Chapter chapter{fonts, strategy, "<p>" + call +
        "<a role='doc-noteref' href='#m'>[2]</a></p>"
        "<aside id='n' role='doc-footnote'>" + first + "</aside>"
        "<aside id='m' role='doc-footnote'>" + second + "</aside>", 112};
    Host host;
    auto cursor = chapter.open(host);
    assert(cursor.next() && !cursor.done());
    const auto saved = cursor.checkpoint(revision);
    detail::CheckpointReader reader{saved};
    assert(reader.word() == 0x07464c42); // BLF v6
    reader.wide(); // document identity
    for (int i = 0; i < 4; ++i) reader.word(); // page, block, atom and shaping work
    for (auto widths = reader.word(); widths; --widths) reader.number();
    reader.word(); reader.word(); reader.number(); // table continuation
    assert(reader.word() == 2);
    const auto start = saved.size() - reader.data.size();
    struct Target { std::uint32_t index, line; };
    const Target a{reader.word(), reader.word()}, b{reader.word(), reader.word()};
    assert(a.index != b.index && a.line > 0 && b.line > 0);
    Host fresh;
    auto restored = chapter.open(fresh);
    const auto reject = [&](Target x, Target y) {
        detail::CheckpointWriter bad;
        bad.data.assign(saved.begin(), saved.begin() + start);
        for (const auto& next : {x, y}) {
            bad.word(next.index);
            bad.word(next.line);
        }
        bad.data.insert(bad.data.end(), reader.data.begin(), reader.data.end() - 8);
        bad.wide(detail::checksum(bad.data));
        throws<std::invalid_argument>([&] { restored.restore(bad.data, revision); });
        assert(!restored.pages_emitted() && restored.scene().anchors.empty() &&
               restored.scene().commands.empty() && restored.scene().links.empty());
    };
    reject({a.index, a.line + 1}, b);
    reject({a.index, a.line - 1}, b);
    reject(a, {b.index, UINT32_MAX});
    reject(b, a);
    reject(a, a);
    restored.restore(saved, revision);
    assert(restored.checkpoint(revision) == saved);
    assert(serialize_scene(restored.finish()) == serialize_scene(cursor.finish()));
}

void last_line(const FontResolver& fonts, ParagraphStrategy strategy) {
    // The call would be the fifth and last line of the first page without
    // the reservation. Move the whole line with its note, never just the link.
    Chapter chapter{fonts, strategy, "<p id='lines'>A<br/>B<br/>C<br/>Fourth<br/>Signal" + call + "</p>"
        "<aside id='n' epub:type='footnote'>Light</aside>"};
    const auto continuous = chapter.scroll("ABCFourthSignal[1]Light");
    chapter.height = anchor(continuous, "lines").bounds.height;
    for (bool extra : {false, true}) {
        if (extra) chapter.height += 2 * anchor(continuous, "n").bounds.height;
        const auto scene = chapter.verify("ABCFourthSignal[1]Light");
        const unsigned target = extra ? 0 : 1;
        assert(page(word(scene, "Fourth"), chapter.height) == 0);
        assert(page(word(scene, "Signal"), chapter.height) == target);
        assert(page(word(scene, "[1]"), chapter.height) == target);
        assert(page(anchor(scene, "n").bounds, chapter.height) == target);
        assert(bottom(word(scene, "Signal")) < word(scene, "Light").y);
        link(scene, "[1]", "n", true);
    }

    // With just one body line per sheet, no amount of backtracking can
    // accommodate a note beside its citation. The next sheet must advance
    // even when the separator and the first note line cannot both fit.
    Chapter tight{fonts, strategy, "<p id='line'>Call" + call + "</p>"
        "<aside id='n' epub:type='footnote'>Light</aside>"};
    tight.height = anchor(tight.scroll("Call[1]Light"), "line").bounds.height;
    const auto scene = tight.verify("Call[1]Light");
    assert(scene.height == 2 * tight.height && page(word(scene, "[1]"), tight.height) == 0);
    assert(page(word(scene, "Light"), tight.height) == 1);
    link(scene, "[1]", "n", true);
}

void attached_call(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<p>海辺の駅から" + call +
        "</p><aside role='doc-footnote' id='n'>説明</aside>"};
    const auto source = "海辺の駅から[1]説明";
    const auto wide = chapter.scroll(source);
    chapter.width = right(word(wide, "ら"));
    const auto narrow = chapter.verify(source);
    const auto label = word(narrow, "[1]");
    assert(label.y > word(narrow, "海").y);
    assert(label.y == word(narrow, "ら").y);
}

// Long notes must advance on every intervening sheet. The first queued
// figure should fit above the mandatory line even when it would not fit
// above the larger, provisional reservation. A full sheet image waits.
void shared_float(const FontResolver& fonts, ParagraphStrategy strategy) {
    for (int image_height : {86, 120}) {
        Chapter chapter{fonts, strategy, "<p>Call" + call + "</p>"
            "<img id='beacon' src='light' style='float:left;width:84px;height:" +
            std::to_string(image_height) + "px'/><p>Port<br/>Dock<br/>Pier<br/>Bay<br/>Buoy</p>"
            "<aside id='n' epub:type='footnote'>One<br/>Two<br/>Three<br/>Four<br/>Five<br/>Six"
            "<br/>Seven<br/>Eight<br/>Nine<br/>Ten<br/>End" + back + "</aside>", 120};
        const auto scene = chapter.verify("Call[1]PortDockPierBayBuoyOneTwoThreeFourFiveSixSevenEightNineTenEndBack");
        const auto image = anchor(scene, "beacon").bounds;
        const auto last = page(word(scene, "Back"), chapter.height);
        assert(page(word(scene, "Port"), chapter.height) == 0);
        assert(image.height == image_height && image.x == 0);
        assert(page(anchor(scene, "n").bounds, chapter.height) == 0);
        if (image_height == 86) {
            assert(image.y == chapter.height && last > 1);
            const auto line = word(scene, "Bay");
            assert(page(line, chapter.height) == 1 && line.x >= right(image));
        } else {
            assert(page(image, chapter.height) == last + 1);
        }
        unsigned current = 0;
        for (const auto* text : {"One", "Two", "Three", "Four", "Five", "Six",
                                 "Seven", "Eight", "Nine", "Ten", "End", "Back"}) {
            const auto box = word(scene, text);
            const auto at = page(box, chapter.height);
            assert(at == current || at == current + 1);
            if (at == page(image, chapter.height)) assert(box.y >= bottom(image));
            current = at;
        }
        link(scene, "[1]", "n", true);
        link(scene, "Back", "r", false);
    }
}

// An internal break moves the last two lines of prose. A footnote moves
// only if its call belongs to those lines, including the return link.
void kept_tail(const FontResolver& fonts, ParagraphStrategy strategy) {
    for (bool near_end : {false, true}) {
        const auto start = near_end ? "Lake" : "Lake" + call;
        const auto end = near_end ? "Gulf" + call : "Gulf";
        Chapter chapter{fonts, strategy, "<p id='para' style='break-after:avoid;orphans:2;widows:2'>" +
            start + "<br/>Wind<br/>Sail<br/>" + end + "</p><p>End</p>"
            "<aside id='n' epub:type='footnote'>Note" + back + "</aside>", 110};
        const auto scene = chapter.verify(near_end ? "LakeWindSailGulf[1]EndNoteBack" :
                                                    "Lake[1]WindSailGulfEndNoteBack");
        assert(scene.height == 220 && anchor(scene, "para").bounds.height == 40);
        assert(page(word(scene, "Wind"), 110) == 0 && page(word(scene, "Sail"), 110) == 1);
        assert(page(word(scene, "End"), 110) == 1);
        for (const auto* text : {"[1]", "Note", "Back"})
            assert(page(word(scene, text), 110) == (near_end ? 1 : 0));
        link(scene, "[1]", "n", true);
        link(scene, "Back", "r", false);
    }
}

void lazy_tail(const FontResolver& fonts, ParagraphStrategy strategy) {
    std::string tail;
    for (int i = 0; i < 120; ++i) tail += "<p>River</p>";
    Chapter chapter{fonts, strategy, "<p>Call" + call + "</p><aside role='doc-footnote' id='n'>" +
        tail + "<p>End" + back + "</p></aside>", 112};
    Host host;
    PageOptions options;
    std::size_t last = 0;
    bool cancel = false;
    options.paragraph_ready = [&](std::size_t i, const ParagraphStats&) {
        last = std::max(last, i);
        if (cancel) throw Cancel{};
    };
    auto cursor = chapter.open(host, options);
    assert(cursor.next() && !cursor.done());
    assert(last > 0 && last < 120);
    const auto first = cursor.checkpoint(revision);
    const auto before = last;
    cancel = true;
    throws<Cancel>([&] { cursor.next(); });
    assert(last > before && last < 120 && cursor.checkpoint(revision) == first);
    cancel = false;
    const auto full = cursor.finish();
    assert(last == 121 && SceneTextIndex(full).find_text("River", 121).size() == 120);
    Host fresh;
    last = 0;
    auto restored = chapter.open(fresh, options);
    restored.restore(first, revision);
    assert(last > 0 && last < 120);
    assert(serialize_scene(restored.finish()) == serialize_scene(full));
}

void compact_note(const FontResolver& fonts, ParagraphStrategy strategy) {
    // A short note fits on a fresh page. Leave a first-line-sized slot on
    // the current page and check the call and entire note move together.
    Chapter chapter{fonts, strategy, "<p>One<br/>Two<br/>Three<br/>Four<br/>Five<br/>Call" +
        call + "</p><aside role='doc-footnote' id='n'>Start<br/>Finish" + back + "</aside>"};
    const auto scene = chapter.verify("OneTwoThreeFourFiveCall[1]StartFinishBack");
    assert(page(word(scene, "Five"), chapter.height) == 0);
    for (auto label : {"Call", "[1]", "Start", "Finish", "Back"})
        assert(page(word(scene, label), chapter.height) == 1);

    // A note exceeded the sheet even without body or separator. Fail
    // before publishing the reference, with no partial page to undo.
    Chapter impossible{fonts, strategy, "<p>Call" + call + "</p><aside role='doc-footnote' id='n' "
        "style='font-size:180px;line-height:200px'>X</aside>"};
    Host host;
    auto cursor = impossible.open(host);
    for (int i = 0; i < 2; ++i) {
        throws<std::length_error>([&] { cursor.next(); });
        assert(!cursor.pages_emitted() && cursor.scene().commands.empty() &&
               cursor.scene().anchors.empty() && cursor.scene().links.empty());
    }
}

void decorated_note(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, "<p>Call" + call + "</p><aside role='doc-footnote' id='n' "
        "style='padding:4px 0;border-top:2px solid red;border-bottom:3px solid blue'>"
        "<p>Alpha</p><p>Bravo</p><p>Charlie</p><p>Delta</p><p>Echo</p>"
        "<p>Foxtrot</p><p>Golf</p><p>Hotel</p><p>India</p></aside>", 112};
    const auto scene = chapter.verify("Call[1]AlphaBravoCharlieDeltaEchoFoxtrotGolfHotelIndia");
    std::vector<Box> rules;
    for (const auto& c : scene.commands) if (c.kind == CommandKind::Fill) rules.push_back(c.box);
    assert(rules.size() == 2 && rules.front().y >= bottom(word(scene, "Call")));
    assert(page(rules.front(), chapter.height) == 0 && page(rules.back(), chapter.height) > 0);
    assert(bottom(rules.front()) + 4 <= word(scene, "Alpha").y);
    assert(bottom(word(scene, "India")) + 4 <= rules.back().y);
    assert(bottom(rules.back()) == scene.height);
}

void interrupted_columns(const FontResolver& fonts, ParagraphStrategy strategy) {
    // Column one finishes the short note. Column two refers to it again
    // and starts a long note that continues in column three and later pages.
    std::string rows, text;
    for (int i = 0; i < 30; ++i) {
        rows += "<p>Rain</p>";
        text += "Rain";
    }
    Chapter chapter{fonts, strategy, "<p>Pier" + call + "</p>"
        "<p style='break-before:column'>Port<a role='doc-noteref' href='#n'>[2]</a>"
        "<a id='r3' role='doc-noteref' href='#m'>[3]</a></p>"
        "<aside id='n' role='doc-footnote'>Moon" + back + "</aside>"
        "<aside id='m' role='doc-footnote'><p>Start</p>" + rows +
        "<p>Last<a href='#r3'>Home</a></p></aside>", 112, 704};
    PageOptions options;
    options.columns = ColumnOptions{3, 0, 16, ColumnFill::BalanceAll};
    Host control, host;
    auto reference = chapter.open(control, options);
    auto fail = LayoutStage::PreviewLayoutFrontier;
    options.stage_ready = [&](LayoutStage stage) { if (stage == fail) throw Cancel{}; };
    auto cursor = chapter.open(host, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.done() && !cursor.pages_emitted() && cursor.scene().commands.empty() &&
           cursor.scene().links.empty() && cursor.scene().anchors.empty() &&
           cursor.scene().column_fragments.empty() && cursor.scene().fragmentation_breaks.empty());

    // The retry must reproduce the completed note, restore the pending
    // line offset, and keep every checkpoint byte-identical to a clean run.
    fail = LayoutStage::LayoutComplete;
    std::vector<std::uint8_t> first, tail;
    while (reference.next() && !reference.done()) {
        assert(cursor.next() && !cursor.done());
        assert(cursor.pages_emitted() == reference.pages_emitted());
        tail = reference.checkpoint(revision);
        assert(cursor.checkpoint(revision) == tail);
        if (first.empty()) {
            first = tail;
            const auto& page = cursor.scene();
            const auto& columns = page.column_fragments;
            assert(columns.size() == 3 && page.footnotes_in_flow);
            assert(contains(columns[0].bounds, word(page, "Moon")));
            assert(contains(columns[1].bounds, word(page, "[2]")));
            assert(contains(columns[1].bounds, word(page, "Start")));
            const auto& third = columns[2];
            assert(std::any_of(page.commands.begin() + third.command_begin,
                               page.commands.begin() + third.command_end,
                               [](const auto& c) { return c.kind == CommandKind::Text && c.text == "Rain"; }));
        }
    }
    assert(reference.done() && cursor.pages_emitted() >= 2);
    const auto prefix = serialize_scene(cursor.scene());
    for (auto stage : {LayoutStage::LayoutComplete, LayoutStage::FullPaintComplete}) {
        fail = stage;
        throws<Cancel>([&] { cursor.next(); });
        assert(!cursor.done() && cursor.checkpoint(revision) == tail);
        assert(serialize_scene(cursor.scene()) == prefix);
    }
    fail = LayoutStage::PreviewLayoutFrontier;
    assert(cursor.next() && cursor.done());
    const auto full = serialize_scene(reference.scene());
    assert(serialize_scene(cursor.scene()) == full);
    sources(cursor.scene(), chapter.height, "Pier[1]Port[2][3]MoonBackStart" + text + "LastHome");
    link(cursor.scene(), "[2]", "n", true);
    link(cursor.scene(), "[3]", "m", true);
    link(cursor.scene(), "Home", "r3", false);
    Host fresh;
    auto restored = chapter.open(fresh, options);
    restored.restore(first, revision);
    assert(restored.checkpoint(revision) == first && serialize_scene(restored.finish()) == full);
}

void long_note(const FontResolver& fonts, ParagraphStrategy strategy) {
    std::string text;
    for (int i = 0; i < 36; ++i) text += "海辺の駅から";
    const auto passage = "First" + text + "Last";
    const auto expected = "FinalCall[1]" + passage + "Back";
    Chapter chapter{fonts, strategy, "<p>Final</p><p>Call" + call + "</p>"
        "<aside id='n' epub:type='footnote'><p>First</p><p>" + text +
        "</p><p>Last" + back + "</p></aside>", 112};
    const auto scene = chapter.verify(expected);
    const auto pages = static_cast<unsigned>(scene.height / chapter.height);
    assert(pages >= 3);
    link(scene, "[1]", "n", true);
    link(scene, "Back", "r", false);
    const auto target = anchor(scene, "n");
    assert(target.footnote && target.footnote_text.find("First") != std::string::npos);
    assert(contains(target.bounds, word(scene, "First")) && bottom(target.bounds) <= chapter.height);
    assert(page(word(scene, "First"), chapter.height) == page(word(scene, "[1]"), chapter.height));
    assert(page(word(scene, "Final"), chapter.height) == 0);
    assert(page(word(scene, "Back"), chapter.height) == pages - 1);
    SceneTextIndex index(scene);
    const auto range = find(index, passage);
    const auto quote = index.capture_selector(range);
    assert(quote && quote->exact == passage);
    for (unsigned p = 0; p < pages; ++p) {
        const auto lines = index.selection_geometry(range.start, range.end,
                                                     p * chapter.height, (p + 1) * chapter.height);
        assert(!lines.empty());
        for (const auto& line : lines)
            assert(page(line.bounds, chapter.height) == p && bottom(line.bounds) <= (p + 1) * chapter.height);
    }
    auto wider = chapter;
    wider.width *= 2;
    const auto compact = wider.verify(expected);
    assert(compact.height < scene.height);
    const auto resolved = SceneTextIndex(compact).resolve_selector(*quote);
    assert(resolved && resolved->range == range);
    const auto scroll = chapter.scroll(expected);
    const auto in_place = SceneTextIndex(scroll).resolve_selector(*quote);
    assert(in_place && in_place->range == range);

    // Cancel after the entire first sheet (including the first footnote
    // fragment) was built and again before publication of the terminal sheet.
    Host host;
    auto fail = LayoutStage::PreviewLayoutFrontier;
    PageOptions options;
    options.stage_ready = [&](LayoutStage stage) { if (stage == fail) throw Cancel{}; };
    auto cursor = chapter.open(host, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.pages_emitted() && cursor.scene().commands.empty() &&
           cursor.scene().anchors.empty() && cursor.scene().links.empty());
    fail = LayoutStage::LayoutComplete;
    assert(cursor.next());
    const auto prefix = cursor.checkpoint(revision);
    link(cursor.scene(), "[1]", "n", true);
    assert(anchor(cursor.scene(), "n").bounds == target.bounds);
    while (cursor.pages_emitted() < pages - 1) assert(cursor.next());
    const auto tail = cursor.checkpoint(revision);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.done() && cursor.checkpoint(revision) == tail);
    fail = LayoutStage::PreviewLayoutFrontier;
    assert(serialize_scene(cursor.finish()) == serialize_scene(scene));

    // A restored tail must use the new host's font handles, even for source
    // commands and link regions that were already in the first page.
    Host fresh;
    fresh.id = 500;
    auto resumed = chapter.open(fresh);
    resumed.restore(prefix, revision);
    const auto remapped = resumed.finish();
    sources(remapped, chapter.height, expected);
    link(remapped, "[1]", "n", true);
    link(remapped, "Back", "r", false);
    for (const auto& c : remapped.commands) if (c.kind == CommandKind::Text) assert(c.font > 500);
}

// A list of notes after the text keeps its place there, in either direction.
// The page list must not add the same notes again after the last page.
void listed_notes(const FontResolver& fonts, ParagraphStrategy strategy) {
    std::string body, list;
    for (int i = 1; i <= 12; ++i) {
        const auto n = std::to_string(i);
        body += "<p>Text <a epub:type='noteref' href='#n" + n + "' id='r" + n + "'>[" + n + "]</a> of the story.</p>";
        list += "<li id='n" + n + "' class='duokan-footnote-item'><p><a href='#r" + n + "'>Back</a> A note.</p></li>";
    }
    const Chapter chapter{fonts, strategy, body + "<ol class='duokan-footnote-content'>" + list + "</ol>"};
    for (const auto mode : {bookcore::WritingMode::HorizontalTb, bookcore::WritingMode::VerticalRl}) {
        PageOptions options;
        options.writing_mode = mode;
        Host host;
        const auto scene = chapter.open(host, options).finish();
        assert(scene.footnotes_in_flow);
        assert(SceneTextIndex(scene).find_text("A note.").size() == 12);
        composed(scene, chapter.height);
        composed(deserialize_scene(serialize_scene(scene)), chapter.height);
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
        local_note(fonts, strategy);
        shared_targets(fonts, strategy);
        ordinary_link(fonts, strategy);
        completed_note(fonts, strategy);
        continuation_integrity(fonts, strategy);
        last_line(fonts, strategy);
        attached_call(fonts, strategy);
        kept_tail(fonts, strategy);
        shared_float(fonts, strategy);
        lazy_tail(fonts, strategy);
        compact_note(fonts, strategy);
        decorated_note(fonts, strategy);
        interrupted_columns(fonts, strategy);
        long_note(fonts, strategy);
        listed_notes(fonts, strategy);
    }
}
