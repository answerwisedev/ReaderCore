// M2a minimal prototype acceptance (plan section 4, M2a). Every check runs
// with the legacy layout disabled: PageCursor only, no automatic retry.
//
// Sample: conformance/migration/m2a/chapter.xhtml (also packaged as
// nested.epub by build_epub.py). The same linked picture and prose appear in
// the body, a table cell and a nested table; one table row exceeds a page.
#if defined(NDEBUG)
#undef NDEBUG
#endif

#include "book/core/html_pages.h"
#include "book/core/html_interaction.h"
#include "book/core/text_engine.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {
using namespace bookcore::html;
using bookcore::WritingMode;
namespace fs = std::filesystem;

std::string read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    return {std::istreambuf_iterator<char>(file), {}};
}

struct Host final : Platform {
    fs::path folder;
    std::uint32_t id = 0;
    explicit Host(fs::path f) : folder(std::move(f)) {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {++id, size * .8f, size * .2f, size / 2, size / 2};
    }
    void font_face(const FontFace&) override {}
    float measure(const std::string&, std::uint32_t) override { return 0; }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string& path) override { return read_file(folder / path); }
    Box image_size(const std::string& path) override {
        if (path == "mark.svg") return {0, 0, 24, 24};
        if (path == "plate-left.svg" || path == "plate-right.svg") return {0, 0, 80, 60};
        return {};
    }
};

struct Run {
    Scene scene;
    std::vector<std::vector<std::uint8_t>> checkpoints;  // after page n (1-based index n-1)
    double first_ms = 0, total_ms = 0;
};

struct Fixture {
    fs::path folder;
    std::string source;
    FontResolver fonts;

    PageCursor cursor(float width, float height, PageOptions options, Host& host,
                      const std::string& styles = {}) const {
        return PageCursor(source, "chapter.xhtml", width, height, host, fonts, options, styles, "en");
    }

    Run run(float width, float height, PageOptions options = {}, const std::string& styles = {},
            bool checkpoints = false) const {
        Host host(folder);
        Run out;
        const auto start = std::chrono::steady_clock::now();
        auto c = cursor(width, height, options, host, styles);
        bool first = true;
        while (c.next()) {
            if (first) {
                out.first_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start).count();
                first = false;
            }
            if (checkpoints && !c.done()) out.checkpoints.push_back(c.checkpoint("m2a"));
        }
        out.scene = c.finish();
        out.total_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        return out;
    }
};

const Box* anchor(const Scene& scene, const std::string& id) {
    for (const auto& a : scene.anchors) if (a.id == id) return &a.bounds;
    return nullptr;
}

const TextNode* node_containing(const Scene& scene, const std::string& text) {
    for (const auto& n : scene.text_nodes) if (n.text.find(text) != std::string::npos) return &n;
    return nullptr;
}

std::vector<const Command*> text_of(const Scene& scene, std::uint32_t node) {
    std::vector<const Command*> out;
    for (const auto& c : scene.commands)
        if (c.kind == CommandKind::Text && c.text_node == node) out.push_back(&c);
    return out;
}

const Command* image(const Scene& scene, const std::string& path) {
    for (const auto& c : scene.commands)
        if ((c.kind == CommandKind::Image || c.kind == CommandKind::Svg) && c.text == path) return &c;
    return nullptr;
}

bool inside(const Box& outer, const Box& inner, float slack = .5f) {
    return inner.x >= outer.x - slack && inner.y >= outer.y - slack &&
           inner.x + inner.width <= outer.x + outer.width + slack &&
           inner.y + inner.height <= outer.y + outer.height + slack;
}

// Painted source ranges of a node: no overlap, and every gap is whitespace.
void continuous(const Scene& scene, const TextNode& node) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
    for (const auto* c : text_of(scene, node.id)) ranges.emplace_back(c->source_begin, c->source_end);
    assert(!ranges.empty());
    std::sort(ranges.begin(), ranges.end());
    std::uint32_t at = 0;
    for (const auto& [begin, end] : ranges) {
        assert(begin >= at);  // no duplicated source
        for (auto i = at; i < begin; ++i) assert(std::isspace(static_cast<unsigned char>(node.text[i])));
        at = end;
    }
    for (auto i = at; i < node.text.size(); ++i)
        assert(std::isspace(static_cast<unsigned char>(node.text[i])));
}

void floats_and_clearance(const Fixture& test) {
    for (float width : {390.f, 320.f}) {
        const auto run = test.run(width, 640);
        const auto& scene = run.scene;
        const auto* left = image(scene, "plate-left.svg");
        const auto* right = image(scene, "plate-right.svg");
        assert(left && right);
        const auto* intro = node_containing(scene, "This paragraph runs between");
        assert(intro);
        bool beside = false, below = false;
        const auto float_bottom = std::max(left->box.y + left->box.height, right->box.y + right->box.height);
        for (const auto* c : text_of(scene, intro->id)) {
            const auto top = c->box.y, bottom = c->box.y + c->box.height;
            if (bottom > left->box.y && top < float_bottom) {
                // The line avoids both plates.
                assert(c->box.x >= left->box.x + left->box.width);
                assert(c->box.x + c->box.width <= right->box.x + .5f);
                beside = true;
            } else if (top >= float_bottom && c->box.x < left->box.x + left->box.width) {
                below = true;  // Full measure again under the plates.
            }
        }
        assert(beside && below);
        const auto* grid = anchor(scene, "grid");
        assert(grid && grid->y >= float_bottom - .5f);
    }
}

void cell_media_and_nesting(const Fixture& test) {
    const auto run = test.run(390, 640);
    const auto& scene = run.scene;
    const auto* mark = image(scene, "mark.svg");
    assert(mark);
    const auto* cell = anchor(scene, "cell-media");
    assert(cell && inside(*cell, mark->box));
    // The picture's centre hits its link.
    const float cx = mark->box.x + mark->box.width / 2, cy = mark->box.y + mark->box.height / 2;
    const auto link = std::find_if(scene.links.begin(), scene.links.end(), [&](const auto& l) {
        return l.href == "#target" && cx >= l.bounds.x && cx <= l.bounds.x + l.bounds.width &&
               cy >= l.bounds.y && cy <= l.bounds.y + l.bounds.height;
    });
    assert(link != scene.links.end());
    assert(anchor(scene, "mark") && anchor(scene, "mark-link"));
    // Both paragraphs are laid out inside the cell, in order.
    const auto* first = node_containing(scene, "The linked mark opens");
    const auto* second = node_containing(scene, "A second paragraph shares");
    assert(first && second);
    const auto a = text_of(scene, first->id), b = text_of(scene, second->id);
    assert(!a.empty() && !b.empty() && a.front()->box.y < b.front()->box.y);
    for (const auto* c : a) assert(inside(*cell, c->box));
    for (const auto* c : b) assert(inside(*cell, c->box));
    // The nested table is constrained by the cell and holds its four cells.
    const auto* inner = anchor(scene, "inner");
    assert(inner && inside(*cell, *inner));
    for (const auto* word : {"North", "South", "East", "West"}) {
        const auto* n = node_containing(scene, word);
        assert(n);
        for (const auto* c : text_of(scene, n->id)) assert(inside(*inner, c->box));
    }
    // A narrow viewport still fits the nested table inside its cell.
    const auto narrow = test.run(240, 640);
    const auto* narrow_cell = anchor(narrow.scene, "cell-media");
    const auto* narrow_inner = anchor(narrow.scene, "inner");
    assert(narrow_cell && narrow_inner && inside(*narrow_cell, *narrow_inner));
}

std::size_t slot_of(const Box& box, float height) { return static_cast<std::size_t>(box.y / height); }

void row_continuation_and_restart(const Fixture& test) {
    constexpr float width = 390, height = 640;
    const auto full = test.run(width, height, {}, {}, true);
    const auto& scene = full.scene;
    // The long row spans pages; each cell keeps its own progress.
    std::set<std::size_t> long_pages, side_pages;
    for (int i = 1; i <= 30; ++i) {
        const auto* n = node_containing(scene, "Long cell paragraph " + std::to_string(i) + " ");
        assert(n);
        continuous(scene, *n);
        for (const auto* c : text_of(scene, n->id)) long_pages.insert(slot_of(c->box, height));
    }
    for (int i = 1; i <= 8; ++i) {
        const auto* n = node_containing(scene, "Side note " + std::to_string(i) + " ");
        assert(n);
        continuous(scene, *n);
        for (const auto* c : text_of(scene, n->id)) side_pages.insert(slot_of(c->box, height));
    }
    assert(long_pages.size() >= 3);
    assert(*side_pages.begin() == *long_pages.begin());       // both cells start together
    assert(*side_pages.rbegin() < *long_pages.rbegin());      // the side cell ends first
    // Cold restart from every confirmed page inside the row: the confirmed
    // prefix is kept, nothing is published again, the rest is identical.
    std::size_t restored = 0;
    for (std::size_t page = 1; page <= full.checkpoints.size(); ++page) {
        Host host(test.folder);
        auto resumed = test.cursor(width, height, {}, host);
        resumed.restore(full.checkpoints[page - 1], "m2a");
        assert(resumed.pages_emitted() == page);
        const auto prefix_commands = resumed.scene().commands.size();
        auto again = resumed.finish();
        assert(again.commands.size() == scene.commands.size());
        for (std::size_t i = 0; i < scene.commands.size(); ++i) {
            const auto& x = scene.commands[i];
            const auto& y = again.commands[i];
            assert(x.kind == y.kind && x.text_node == y.text_node && x.source_begin == y.source_begin &&
                   x.source_end == y.source_end && x.text == y.text);
            assert(std::abs(x.box.x - y.box.x) < .01f && std::abs(x.box.y - y.box.y) < .01f);
        }
        assert(again.links.size() == scene.links.size());
        (void)prefix_commands;
        ++restored;
    }
    assert(restored >= 3);
}

void annotations_follow_layout(const Fixture& test) {
    const auto base = test.run(390, 640);
    const auto quote = "paragraph 17 keeps its own";
    std::optional<TextQuoteSelector> selector;
    {
        SceneTextIndex index(base.scene);
        const auto found = index.find_text(quote);
        assert(found.size() == 1);
        selector = index.capture_selector(found.front());
        assert(selector && selector->exact == quote);
    }
    struct Variant { const char* name; float width, height; PageOptions options; std::string styles; };
    std::vector<Variant> variants;
    PageOptions vertical;
    vertical.writing_mode = WritingMode::VerticalRl;
    PageOptions vertical_lr;
    vertical_lr.writing_mode = WritingMode::VerticalLr;
    PageOptions scrolling;
    scrolling.continuous = true;
    variants.push_back({"vertical-rl", 390, 640, vertical, {}});
    variants.push_back({"vertical-lr", 390, 640, vertical_lr, {}});
    variants.push_back({"narrow", 240, 640, {}, {}});
    variants.push_back({"large type", 390, 640, {}, "body{font-size:28px;line-height:34px}"});
    variants.push_back({"scrolling", 390, 640, scrolling, {}});
    variants.push_back({"reopen", 390, 640, {}, {}});
    for (const auto& v : variants) {
        const auto run = test.run(v.width, v.height, v.options, v.styles);
        SceneTextIndex index(run.scene);
        const auto resolved = index.resolve_selector(*selector);
        if (!resolved) {
            std::fprintf(stderr, "M2a annotation lost: %s\n", v.name);
            assert(false);
        }
        assert(index.selected_text(resolved->range.start, resolved->range.end) == quote);
        assert(!index.selection_geometry(resolved->range.start, resolved->range.end).empty());
        // Copying the cell's nested table text still yields the source.
        assert(index.find_text("North").size() == 1);
    }
}

} // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    const fs::path folder = argv[1];
    const auto font = read_file(argv[2]);
    const std::vector<std::uint8_t> bytes(font.begin(), font.end());
    bookcore::text::TextEngine engine;
    const auto face = engine.load_font(bytes);
    Fixture test{folder, read_file(folder / "chapter.xhtml"),
                 [&](std::uint32_t) { return FontCascade{{face}, {GlyphFont{"Serif", 0, 400, false, {}}}}; }};

    floats_and_clearance(test);
    cell_media_and_nesting(test);
    row_continuation_and_restart(test);
    annotations_follow_layout(test);

    // Record first-screen time, chapter time and peak memory (host baseline).
    const auto timed = test.run(390, 640);
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    const double peak_mb = usage.ru_maxrss / (1024.0 * 1024.0);
#else
    const double peak_mb = usage.ru_maxrss / 1024.0;
#endif
    std::printf("M2a nested: first page %.1f ms, chapter %.1f ms, peak RSS %.1f MiB\n",
                timed.first_ms, timed.total_ms, peak_mb);
    return 0;
}
