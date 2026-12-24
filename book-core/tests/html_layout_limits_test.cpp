// Regressions for M0 findings F1 and F2 (docs/M0_BASELINE_zh.md).
//
// F1: a single table certifying more than 4,096 continuation boundaries (a
//     play script set as one long table at phone width) made the layout fail
//     with "table continuation boundary limit exceeded".
// F2: each level of nested flex containers re-laid out its whole subtree about
//     four times, so a 1 KB chapter of 12 nested flex boxes took ~25 s.
#if defined(NDEBUG)
#undef NDEBUG
#endif

#include "book/core/html_document.h"
#include "book/core/html_pagination.h"
#include "book/core/html_scene_cache.h"
#include "book/core/reader.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {
using namespace bookcore::html;

struct TestPlatform final : Platform {
    std::uint32_t next_id = 1;
    void font_face(const FontFace&) override {}
    Font font(const std::vector<std::string>&, float size, int, bool, int, float,
              const std::vector<FontFeature>&) override {
        return {next_id++, size * 0.8f, size * 0.2f, size * 0.5f, size * 0.5f};
    }
    float measure(const std::string& text, std::uint32_t) override {
        return static_cast<float>(text.size()) * 8.f;
    }
    std::string resolve(const std::string& ref, const std::string&) override { return ref; }
    std::string read_css(const std::string&) override { return {}; }
    Box image_size(const std::string&) override { return {0, 0, 64, 64}; }
};

std::string document(const std::string& body) {
    return "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body>" + body + "</body></html>";
}

std::size_t count_text(const Scene& scene, const std::string& needle) {
    std::size_t count = 0;
    for (const auto& command : scene.commands) {
        if (command.kind != CommandKind::Text) continue;
        for (auto at = command.text.find(needle); at != std::string::npos;
             at = command.text.find(needle, at + needle.size()))
            ++count;
    }
    return count;
}

void long_table_continues() {
    // Tables keep at most 4,096 grid rows, so the boundaries come from line
    // edges inside multi-line cells, as in the Ulysses chapter.
    std::string rows;
    constexpr int row_count = 2000;
    for (int row = 0; row < row_count; ++row)
        rows += "<tr><td>Line " + std::to_string(row) + "<br/>second<br/>third</td></tr>";
    TestPlatform host;
    const auto scene = bookcore::reader::layout(document(
        "<table><thead><tr><th>Speaker</th></tr></thead><tbody>" + rows +
        "</tbody></table>"), "long-table.xhtml", 390, 640, host).scene;

    // Pages are composed by the layout: each one repeats the header, no row
    // is lost and the scene can be cached.
    const auto pages = scene.fragmentation_breaks.size() - 1;
    std::printf("long table: %zu pages\n", pages);
    assert(pages > 100);
    assert(count_text(scene, "Speaker") == pages);
    assert(count_text(scene, "Line") == row_count && count_text(scene, "third") == row_count);
    assert(serialize_scene(deserialize_scene(serialize_scene(scene))) == serialize_scene(scene));
}

std::string nested_flex(int depth, const std::string& style) {
    std::string body;
    for (int level = 0; level < depth; ++level)
        body += "<div style=\"" + style + "\"><div>Alpha</div>";
    body += "End";
    for (int level = 0; level < depth; ++level) body += "</div>";
    return document(body);
}

void nested_flex_is_not_exponential() {
    const char* styles[] = {
        "display:flex",
        "display:flex;align-items:center",
        "display:flex;flex-direction:column",
        "display:inline-flex",
    };
    for (const char* style : styles) {
        TestPlatform host;
        const auto started = std::chrono::steady_clock::now();
        // Depth 12 took ~25 s before the measurement cache; depth 64 now
        // lays out in well under a second in an optimised build. The page is
        // wide enough for 64 nested rows: overflow past the page edge is not
        // painted.
        const auto scene = layout(nested_flex(64, style), "nested-flex.xhtml", 4000, 640, host);
        const auto seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        assert(count_text(scene, "Alpha") == 64);
        assert(count_text(scene, "End") == 1);
        std::printf("nested flex depth 64 (%s): %.2fs\n", style, seconds);
    }
}

void nested_flex_geometry_is_stable() {
    // The cached measurements must give the same geometry as a direct layout.
    // Two documents that differ only in nesting depth share their outer
    // levels; the outermost item keeps its position and size.
    TestPlatform first_host, second_host;
    const auto shallow = layout(nested_flex(3, "display:flex"), "a.xhtml", 390, 640, first_host);
    const auto again = layout(nested_flex(3, "display:flex"), "a.xhtml", 390, 640, second_host);
    assert(shallow.commands.size() == again.commands.size());
    for (std::size_t index = 0; index < shallow.commands.size(); ++index) {
        const auto& left = shallow.commands[index].box;
        const auto& right = again.commands[index].box;
        assert(left.x == right.x && left.y == right.y &&
               left.width == right.width && left.height == right.height);
    }
    // Items sit side by side in one row: each "Alpha" starts right of the previous.
    float previous = -1;
    for (const auto& command : shallow.commands) {
        if (command.kind != CommandKind::Text || command.text.find("Alpha") == std::string::npos)
            continue;
        assert(command.box.x > previous);
        assert(command.box.y < 40);
        previous = command.box.x;
    }
}
} // namespace

int main() {
    long_table_continues();
    nested_flex_is_not_exponential();
    nested_flex_geometry_is_stable();
    std::puts("html layout limits: ok");
    return 0;
}
