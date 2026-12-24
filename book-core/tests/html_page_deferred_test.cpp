#if defined(NDEBUG)
#error "Deferred float tests require assertions"
#endif
#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"
#include "../src/html_checkpoint.h" // wire primitives for checksummed negative fixtures

#include <algorithm>
#include <cassert>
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
constexpr float width = 192, height = 120, epsilon = .001f;
constexpr auto revision = "field-jp-floats-v1";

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
    Box image_size(const std::string&) override { return {0, 0, 64, 44}; }
};

template<class Exception, class Fn> void throws(Fn fn) {
    try { fn(); }
    catch (const Exception&) { return; }
    assert(false);
}

float right(const Box& b) { return b.x + b.width; }
float bottom(const Box& b) { return b.y + b.height; }
unsigned page(const Box& b) { return static_cast<unsigned>(b.y / height); }

const Box& anchor(const Scene& scene, const std::string& id) {
    const auto match = [&](const auto& a) { return a.id == id; };
    assert(std::count_if(scene.anchors.begin(), scene.anchors.end(), match) == 1);
    return std::find_if(scene.anchors.begin(), scene.anchors.end(), match)->bounds;
}

const Command& word(const Scene& scene, const std::string& value) {
    const auto match = [&](const auto& c) { return c.kind == CommandKind::Text && c.text == value; };
    assert(std::count_if(scene.commands.begin(), scene.commands.end(), match) == 1);
    return *std::find_if(scene.commands.begin(), scene.commands.end(), match);
}

// Captions can be physically later than the text that follows them in the
// chapter. Recover DOM order by node id and keep independent image order.
void content(const Scene& scene, const std::string& expected, const std::vector<std::string>& images,
             bool continuous = false) {
    assert(scene.warnings.empty() && scene.width == width && scene.height >= height);
    std::map<std::uint32_t, std::string> painted;
    std::vector<std::string> media;
    std::vector<Box> occupied;
    std::set<unsigned> used;
    SceneTextIndex index(scene);
    for (const auto& c : scene.commands) {
        const auto& b = c.box;
        assert(b.x >= 0 && b.y >= 0 && right(b) <= width + epsilon && bottom(b) <= scene.height + epsilon);
        if (!continuous) assert(bottom(b) <= (page(b) + 1) * height + epsilon);
        if (c.kind != CommandKind::Image && c.kind != CommandKind::Text) continue;
        assert(b.width > 0 && b.height > 0);
        for (const auto& other : occupied)
            assert(right(other) <= b.x + epsilon || right(b) <= other.x + epsilon ||
                   bottom(other) <= b.y + epsilon || bottom(b) <= other.y + epsilon);
        occupied.push_back(b);
        used.insert(page(b));
        if (c.kind == CommandKind::Image) {
            assert(!c.text_node && !c.source_begin && !c.source_end);
            assert(anchor(scene, c.text) == b);
            media.push_back(c.text);
        } else if (!c.text_node) {
            // An automatic hyphen is ink, never a byte of the publication.
            assert((c.text == "-" || c.text == "‐") && !c.source_begin && !c.source_end);
        } else {
            assert(c.text_node && c.shaped_text && !c.shaped_text->runs.empty());
            const auto hit = index.hit_test(b.x + b.width / 2, b.y + b.height / 2, 0);
            assert(hit && hit->anchor.node == c.text_node);
            auto& source = painted[c.text_node];
            assert(c.source_begin == source.size() && c.source_end == c.source_begin + c.text.size());
            source += c.text;
        }
    }
    assert(media == images && !painted.empty());
    if (!continuous) assert(used.size() * height == scene.height);
    std::string actual;
    for (const auto& [id, text] : painted) {
        const auto n = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                    [=](const auto& node) { return node.id == id; });
        assert(n != scene.text_nodes.end() && n->text == text);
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

    PageCursor open(Host& host, PageOptions options = {}) const {
        options.paragraph = strategy;
        const auto source = "<html lang='ja'><style>body,p,figure,figcaption,img,table,tr,td{"
            "margin:0;padding:0;border:0;font:16px/20px serif;orphans:1;widows:1}"
            "table{border-spacing:0;width:100%}</style><body>" + body + "</body></html>";
        return PageCursor(source, "deferred.xhtml", width, height, host, fonts, options);
    }

    Scene verify(const std::string& expected, const std::vector<std::string>& images) const {
        Host host;
        auto cursor = open(host);
        std::vector<std::vector<std::uint8_t>> snapshots;
        while (cursor.next()) {
            assert(cursor.pages_emitted() <= 24);
            if (!cursor.done()) snapshots.push_back(cursor.checkpoint(revision));
        }
        assert(cursor.done() && cursor.scene().height == (snapshots.size() + 1) * height);
        const auto reference = serialize_scene(cursor.scene());
        auto cached = deserialize_scene(reference);
        assert(serialize_scene(cached) == reference);
        content(cached, expected, images);
        for (std::size_t i = 0; i < snapshots.size(); ++i) {
            Host fresh;
            auto resumed = open(fresh);
            const auto& saved = snapshots[i];
            throws<std::invalid_argument>([&] { resumed.restore(saved, "different-images"); });
            resumed.restore(saved, revision);
            assert(resumed.pages_emitted() == i + 1 && resumed.checkpoint(revision) == saved);
            fresh.cancel = true;
            throws<Cancel>([&] { resumed.next(); });
            assert(resumed.checkpoint(revision) == saved);
            fresh.cancel = false;
            assert(serialize_scene(resumed.finish()) == reference);
        }
        return cached;
    }
};

// Four body lines leave two lines of space before the page edge.
const std::string opening = "<p>Start<br/>Near<br/>Path<br/>Gate</p>";
const std::string prefix = "StartNearPathGate";

std::string passage() {
    std::string text;
    for (int i = 0; i < 25; ++i) text += "海辺の駅から";
    return text;
}

// A single text node starts on the original page, wraps beside the float
// only at the next page, and uses the full measure again below its margin.
void wrapping(const Scene& scene, const Box& margin, bool left) {
    assert(margin.y == height && bottom(margin) < 2 * height);
    const auto text = passage();
    const auto body = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
                                    [&](const auto& n) { return n.text == text; });
    assert(body != scene.text_nodes.end());
    std::set<float> alongside;
    bool before = false, after = false, later = false;
    for (const auto& c : scene.commands) {
        if (c.text_node != body->id) continue;
        const auto& b = c.box;
        const bool reclaimed = left ? b.x < right(margin) : right(b) > margin.x;
        if (page(b) == 0) before |= reclaimed;
        else if (b.y < bottom(margin)) {
            assert(left ? b.x >= right(margin) : right(b) <= margin.x);
            alongside.insert(b.y);
        } else if (page(b) == 1) after |= reclaimed;
        else later |= reclaimed;
    }
    assert(before && alongside.size() >= 2 && after && later);
}

void captioned(const FontResolver& fonts, ParagraphStrategy strategy, bool left) {
    const std::string side = left ? "left" : "right";
    Chapter chapter{fonts, strategy, opening +
        "<figure id='plate' style='float:" + side + ";width:64px;padding:2px;margin:3px 9px 5px 7px'>"
        "<img id='cape' src='cape' style='display:block'/><figcaption id='label' style='margin-top:4px'>Cape</figcaption>"
        "</figure><p>Tide</p><p id='prose'>" + passage() + "</p>"};
    const auto expected = prefix + "CapeTide" + passage();
    const auto scene = chapter.verify(expected, {"cape"});
    const auto& plate = anchor(scene, "plate");
    const auto& image = anchor(scene, "cape");
    const auto& label = anchor(scene, "label");
    assert(plate.y == height + 3 && (left ? plate.x == 7 : right(plate) == width - 9));
    assert(image.x == plate.x + 2 && image.y == plate.y + 2 && image.width == 64 && image.height == 44);
    assert(label.y == bottom(image) + 4 && label.x == image.x && bottom(label) == bottom(plate) - 2);
    assert(page(word(scene, "Tide").box) == 0 && page(word(scene, "Cape").box) == 1);
    wrapping(scene, {plate.x - 7, plate.y - 3, plate.width + 16, plate.height + 8}, left);

    SceneTextIndex index(scene);
    const auto hits = index.find_text("CapeTide");
    assert(hits.size() == 1);
    const auto range = hits.front();
    assert(index.selected_text(range.start, range.end) == "CapeTide");
    const auto boxes = index.selection_geometry(range.start, range.end);
    assert(boxes.size() == 2 && page(boxes.front().bounds) == 0 && page(boxes.back().bounds) == 1);
    const auto quote = index.capture_selector(range);
    assert(quote && quote->exact == "CapeTide");

    Host host;
    PageOptions scrolling;
    scrolling.continuous = true;
    const auto scroll = chapter.open(host, scrolling).finish();
    content(scroll, expected, {"cape"}, true);
    assert(anchor(scroll, "plate").y < height);
    const auto resolved = SceneTextIndex(scroll).resolve_selector(*quote);
    assert(resolved && resolved->range == range);

    // On the first page only the post-caption text is visible. Resuming
    // must rebuild both the pending caption and the interrupted paragraph.
    Host preview;
    auto cursor = chapter.open(preview);
    assert(cursor.next() && !cursor.done());
    assert(!SceneInteractionIndex(cursor.scene()).element_anchor("plate"));
    const auto first = SceneTextIndex(cursor.scene()).selection_geometry(range.start, range.end);
    assert(first.size() == 1 && first.front() == boxes.front());
    Host cold;
    cold.id = 500;
    auto resumed = chapter.open(cold);
    resumed.restore(cursor.checkpoint(revision), revision);
    const auto remapped = resumed.finish();
    content(remapped, expected, {"cape"});
    for (const auto& c : remapped.commands) if (c.kind == CommandKind::Text) assert(c.font > 500);
}

void inline_float(const FontResolver& fonts, ParagraphStrategy strategy, bool left) {
    const std::string side = left ? "left" : "right";
    Chapter chapter{fonts, strategy, opening + "<p id='run'><img id='rock' src='rock' style='float:" +
        side + ";width:60px;height:68px;margin:4px'/>" + passage() + "</p>"};
    const auto scene = chapter.verify(prefix + passage(), {"rock"});
    const auto& rock = anchor(scene, "rock");
    assert(rock.y == height + 4 && rock.height == 68 && rock.width == 60);
    assert(left ? rock.x == 4 : right(rock) == width - 4);
    wrapping(scene, {rock.x - 4, rock.y - 4, rock.width + 8, rock.height + 8}, left);
}

void opposite_floats(const FontResolver& fonts, ParagraphStrategy strategy) {
    // Both pending images fit together. A single continued paragraph must
    // reclaim first the left side and then the right side as each float ends.
    Chapter chapter{fonts, strategy, opening +
        "<img id='left' src='left' style='float:left;width:48px;height:60px;margin-right:8px'/>"
        "<img id='right' src='right' style='float:right;width:48px;height:80px;margin-left:8px'/>"
        "<p>" + passage() + "</p>"};
    const auto scene = chapter.verify(prefix + passage(), {"left", "right"});
    const auto& a = anchor(scene, "left");
    const auto& b = anchor(scene, "right");
    assert(a.y == height && b.y == height && a.x == 0 && right(b) == width);
    bool between = false, left = false, full = false;
    for (const auto& cmd : scene.commands) {
        if (cmd.kind != CommandKind::Text || page(cmd.box) != 1) continue;
        const auto& part = cmd.box;
        if (part.y < bottom(a)) {
            assert(part.x >= right(a) + 8 && right(part) <= b.x - 8);
            between = true;
        } else if (part.y < bottom(b)) {
            assert(right(part) <= b.x - 8);
            left |= part.x < right(a);
        } else full |= right(part) > b.x;
    }
    assert(between && left && full);
}

void clear_sides(const FontResolver& fonts, ParagraphStrategy strategy, bool left) {
    const std::string side = left ? "left" : "right";
    const std::string other = left ? "right" : "left";
    for (const std::string& clear : {side, std::string("both")}) {
        Chapter chapter{fonts, strategy, opening + "<img id='boat' src='boat' style='float:" + side +
            ";width:64px;height:60px;margin-bottom:8px'/><p style='clear:" + other +
            "'>Free</p><p style='clear:" + clear + "'>Held</p><p>Next</p>"};
        const auto scene = chapter.verify(prefix + "FreeHeldNext", {"boat"});
        const auto& boat = anchor(scene, "boat");
        const auto& held = word(scene, "Held").box;
        assert(page(word(scene, "Free").box) == 0 && boat.y == height);
        assert(held.y >= bottom(boat) + 8 && page(held) == 1 && held.x == 0);
        assert(word(scene, "Next").box.y >= bottom(held));
    }
}

void barriers(const FontResolver& fonts, ParagraphStrategy strategy) {
    const auto start = opening +
        "<img id='coast' src='coast' style='float:left;width:64px;height:60px;margin-bottom:4px'/>";
    // Both these blocks fit in the old gap. Neither may overtake a pending
    // float, nor may a later paragraph skip the blocked content.
    Chapter picture{fonts, strategy, start +
        "<img id='plate' src='plate' style='display:block;width:100px;height:32px'/><p>End</p>"};
    const auto photos = picture.verify(prefix + "End", {"coast", "plate"});
    assert(anchor(photos, "plate").y >= bottom(anchor(photos, "coast")) + 4);
    assert(word(photos, "End").box.y >= bottom(anchor(photos, "plate")));

    Chapter grid{fonts, strategy, start + "<table id='grid'><tr><td>Row</td></tr></table><p>End</p>"};
    const auto table = grid.verify(prefix + "RowEnd", {"coast"});
    assert(anchor(table, "grid").y >= bottom(anchor(table, "coast")) + 4);
    assert(word(table, "End").box.y >= bottom(word(table, "Row").box));

    Chapter forced{fonts, strategy, start + "<p style='break-before:page'>Fresh</p><p>End</p>"};
    const auto split = forced.verify(prefix + "FreshEnd", {"coast"});
    assert(anchor(split, "coast").y == height && page(word(split, "Fresh").box) == 1);
    assert(word(split, "End").box.y >= bottom(word(split, "Fresh").box));
}

void boundary(const FontResolver& fonts, ParagraphStrategy strategy) {
    // Isolate the page-fit decision using the same markup and resource. The
    // extra pixel must not be removed by shrinking to the remaining space.
    for (int h : {40, 41}) {
        Chapter chapter{fonts, strategy, opening +
            "<img id='edge' src='edge' style='float:left;width:64px;height:" +
            std::to_string(h) + "px'/><p>Fill</p>"};
        const auto scene = chapter.verify(prefix + "Fill", {"edge"});
        const auto& image = anchor(scene, "edge");
        const auto& text = word(scene, "Fill").box;
        assert(image.height == h && page(text) == 0);
        if (h == 40) assert(bottom(image) == height && text.x == right(image));
        else assert(image.y == height && text.x == 0);
    }
}

void queue_tail(const FontResolver& fonts, ParagraphStrategy strategy) {
    // The second image alone would fit the end of the opening page. It
    // cannot pass the first, and neither a stack nor a pair fits on one page.
    Chapter chapter{fonts, strategy, opening +
        "<img id='first' src='first' style='float:left;width:140px;height:86px'/>"
        "<img id='last' src='last' style='float:right;width:96px;height:36px'/>"};
    const auto scene = chapter.verify(prefix, {"first", "last"});
    assert(scene.height == 3 * height);
    assert(anchor(scene, "first").y == height && anchor(scene, "last").y == 2 * height);
    assert(right(anchor(scene, "last")) == width);

    // Fail once after queuing both floats and again after placing the final
    // image. No unconfirmed anchor, image or queue mutation may escape.
    Host host;
    auto fail = LayoutStage::PreviewLayoutFrontier;
    PageOptions options;
    options.stage_ready = [&](LayoutStage stage) { if (stage == fail) throw Cancel{}; };
    auto cursor = chapter.open(host, options);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.pages_emitted() && cursor.scene().commands.empty() && cursor.scene().anchors.empty());
    fail = LayoutStage::FullPaintComplete;
    assert(cursor.next() && cursor.next() && !cursor.done());
    assert(anchor(cursor.scene(), "first") == anchor(scene, "first"));
    assert(!SceneInteractionIndex(cursor.scene()).element_anchor("last"));
    const auto saved = cursor.checkpoint(revision);
    throws<Cancel>([&] { cursor.next(); });
    assert(!cursor.done() && cursor.checkpoint(revision) == saved);
    fail = LayoutStage::PreviewLayoutFrontier;
    assert(serialize_scene(cursor.finish()) == serialize_scene(scene));
}

void continuation_integrity(const Chapter& chapter) {
    Host host;
    auto cursor = chapter.open(host);
    // Two figures have landed, the remaining figures and some confirmed
    // discretionary breaks must all survive the same resume boundary.
    assert(cursor.next() && cursor.next() && cursor.next() && !cursor.done());
    const auto saved = cursor.checkpoint(revision);
    detail::CheckpointReader reader{saved};
    assert(reader.word() == 0x07464c42); // BLF v6
    reader.wide();
    reader.word();
    const auto block = reader.word();
    reader.word(); reader.word(); // atom and shaping work
    for (auto n = reader.word(); n; --n) reader.number();
    reader.number(); reader.number(); // where floats moved its box
    reader.word(); reader.word(); reader.number(); // table continuation
    const auto start = saved.size() - reader.data.size();
    using Queue = std::vector<std::uint32_t>;
    struct End { std::uint32_t next, packed; };
    using Ends = std::vector<End>;
    Queue queue;
    Ends frozen;
    for (auto n = reader.word(); n; --n) queue.push_back(reader.word());
    for (auto n = reader.word(); n; --n) frozen.push_back({reader.word(), reader.word()});
    assert(queue.size() >= 2 && frozen.size() >= 2);
    Host fresh;
    auto resumed = chapter.open(fresh);
    const auto reject = [&](const Queue& figures, const Ends& lines) {
        detail::CheckpointWriter bad;
        bad.data.assign(saved.begin(), saved.begin() + start);
        bad.word(figures.size());
        for (auto f : figures) bad.word(f);
        bad.word(lines.size());
        for (const auto& line : lines) {
            bad.word(line.next);
            bad.word(line.packed);
        }
        bad.data.insert(bad.data.end(), reader.data.begin(), reader.data.end() - 8);
        bad.wide(detail::checksum(bad.data));
        throws<std::invalid_argument>([&] { resumed.restore(bad.data, revision); });
        assert(!resumed.pages_emitted() && resumed.scene().commands.empty() && resumed.scene().anchors.empty());
    };
    auto q = queue;
    std::swap(q[0], q[1]);
    reject(q, frozen);
    q[0] = q[1];
    reject(q, frozen);
    q[0] = 0; // the opening paragraph is not a float
    reject(q, frozen);
    q = queue;
    q.back() = block;
    reject(q, frozen);
    q = queue;
    q.erase(q.begin()); // omitted figure is absent from the saved scene
    reject(q, frozen);
    q = queue;
    q.insert(q.begin(), queue.front() - 1); // already painted
    reject(q, frozen);
    auto ends = frozen;
    ends[1] = ends[0];
    reject(queue, ends);
    ends = frozen;
    ends.front().next = UINT32_MAX;
    reject(queue, ends);
    ends = frozen;
    const auto mark = std::find_if(ends.begin(), ends.end(), [](const auto& e) { return e.packed >> 31; });
    assert(mark != ends.end());
    mark->packed &= 0x7fffffffu; // strip the mark at a confirmed discretionary break
    reject(queue, ends);
    resumed.restore(saved, revision);
    assert(resumed.checkpoint(revision) == saved);
    assert(serialize_scene(resumed.finish()) == serialize_scene(cursor.finish()));
}

void interrupted_bidi(const FontResolver& fonts, ParagraphStrategy strategy) {
    Chapter chapter{fonts, strategy, opening};
    std::vector<std::string> images;
    for (int i = 0; i < 6; ++i) {
        const auto name = "coast" + std::to_string(i);
        const std::string side = i % 2 ? "right" : "left";
        images.push_back(name);
        chapter.body += "<img id='" + name + "' src='" + name + "' style='float:" + side +
                        ";width:100px;height:96px'/>";
    }
    // Force a real RTL run without requiring any glyphs outside FieldJP.
    // The Latin word fits the original line, but needs a discretionary cut
    // when the paragraph restarts in the narrow strip beside each picture.
    chapter.body += "<p lang='en' style='hyphens:auto'>";
    auto expected = prefix;
    for (int i = 0; i < 15; ++i) {
        if (i) chapter.body += "<br/>";
        chapter.body += "<bdo dir='rtl' style='unicode-bidi:bidi-override;direction:rtl'>ABC</bdo>"
                        "<br/>internationalization";
        expected += "ABCinternationalization";
    }
    chapter.body += "</p>";
    const auto scene = chapter.verify(expected, images);
    std::set<unsigned> hyphens, rtl;
    for (const auto& c : scene.commands) {
        if (c.kind != CommandKind::Text) continue;
        if (!c.text_node) hyphens.insert(page(c.box));
        if (c.text == "ABC") {
            assert(c.shaped_text->runs.front().right_to_left);
            rtl.insert(page(c.box));
        }
    }
    assert(!hyphens.contains(0) && hyphens.size() >= 2 && rtl.size() >= 3);
    SceneTextIndex index(scene);
    const auto hits = index.find_text("internationalization");
    assert(hits.size() == 15);
    for (const auto& range : hits) assert(index.selected_text(range.start, range.end) == "internationalization");
    continuation_integrity(chapter);
}

void saturated_queue(const FontResolver& fonts, ParagraphStrategy strategy) {
    // More floats than one queue can hold. Resume admission in order after
    // draining a sheet without manufacturing a blank page or losing the tail.
    Chapter chapter{fonts, strategy, opening};
    std::vector<std::string> images;
    for (int i = 0; i < 65; ++i) {
        const auto name = "photo" + std::to_string(i);
        images.push_back(name);
        chapter.body += "<img id='" + name + "' src='" + name +
                        "' style='float:left;width:48px;height:57px'/>";
    }
    const auto scene = chapter.verify(prefix, images);
    const auto& last = anchor(scene, images.back());
    assert(last.y >= 2 * height && (page(last) + 1) * height == scene.height);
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
        for (bool left : {true, false}) {
            captioned(fonts, strategy, left);
            inline_float(fonts, strategy, left);
            clear_sides(fonts, strategy, left);
        }
        opposite_floats(fonts, strategy);
        barriers(fonts, strategy);
        boundary(fonts, strategy);
        queue_tail(fonts, strategy);
        interrupted_bidi(fonts, strategy);
        saturated_queue(fonts, strategy);
    }
}
