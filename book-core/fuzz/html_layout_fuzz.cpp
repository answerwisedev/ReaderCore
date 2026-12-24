// M0 item 8: HTML and CSS fuzzing of the chapter entry points.
//
// A finding is a crash, a sanitizer report, a hang (caught by the driver's
// watchdog) or a broken progress invariant: every layout must either return
// pages that advance through the scene or throw an explicit exception.
//
// The entry point follows libFuzzer. Where the toolchain ships libFuzzer
// (Linux clang) build with -fsanitize=fuzzer; elsewhere fuzz_main.cpp
// supplies a self-contained mutation driver.
#include "book/core/epub_fixed.h"
#include "book/core/html_pages.h"
#include "book/core/html_scene_cache.h"
#include "book/core/html_interaction.h"
#include "book/core/html_pagination.h"
#include "book/core/reader.h"
#include "book/core/text_engine.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;

struct FuzzPlatform final : Platform {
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
    Box image_size(const std::string& path) override {
        // Books refer to pictures that are missing, empty or broken.
        unsigned kind = 0;
        for (const unsigned char c : path) kind = kind * 31 + c;
        switch (kind % 8) {
        case 0: return {};
        case 1: return {0, 0, 0, 40};
        case 2: return {0, 0, NAN, 64};
        case 3: return {0, 0, 4000, 1};
        case 4: return {0, 0, 1, 9000};
        default: return {0, 0, 64, 64};
        }
    }
};

[[noreturn]] void invariant(const char* what) {
    std::fprintf(stderr, "INVARIANT: %s\n", what);
    std::abort();
}

const std::vector<std::uint8_t>& font_bytes() {
    static const std::vector<std::uint8_t> bytes = [] {
        const char* path = std::getenv("READER_FUZZ_FONT");
#ifdef READER_FUZZ_DEFAULT_FONT
        if (!path) path = READER_FUZZ_DEFAULT_FONT;
#endif
        if (!path) invariant("set READER_FUZZ_FONT to an OpenType font");
        std::ifstream file(path, std::ios::binary);
        if (!file) invariant("cannot read READER_FUZZ_FONT");
        return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(file), {}};
    }();
    return bytes;
}

void check_pages(const Scene& scene, float height) {
    PaginationConfig config;
    config.viewport_height = height;
    config.maximum_pages = 4096;
    const auto pages = paginate_continuous_scene(scene, config);
    if (pages.empty()) invariant("layout returned no page");
    float previous = -1;
    for (const auto& page : pages) {
        if (page.source_bottom < page.source_top) invariant("page ends before it starts");
        // Blank sheets for side-specific breaks may repeat a position, but the
        // sequence never moves backwards.
        if (page.source_top < previous) invariant("page moved backwards");
        previous = page.source_top;
    }
    // Clients keep the scenes they laid out.
    std::set<std::string> ids;
    for (const auto& a : scene.anchors)
        if (a.bounds.width < 0 || a.bounds.height < 0 || !ids.insert(a.id).second) {
            std::fprintf(stderr, "anchor %s %g %g %g %g\n", a.id.c_str(), a.bounds.x, a.bounds.y, a.bounds.width, a.bounds.height);
            invariant("an anchor without a box or given twice");
        }
    const auto saved = serialize_scene(scene);
    if (serialize_scene(deserialize_scene(saved)) != saved) invariant("a saved scene differs");
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 2 || size > 64 * 1024) return 0;
    static bookcore::text::TextEngine engine;
    static const auto face = engine.load_font(font_bytes());
    // The first byte selects the viewport and the entry point; the rest is markup.
    const std::uint8_t mode = data[0];
    static constexpr float widths[] = {120, 360, 390, 720};
    static constexpr float heights[] = {80, 260, 640, 960};
    const float width = widths[mode & 3], height = heights[(mode >> 2) & 3];
    const std::string source(reinterpret_cast<const char*>(data + 1), size - 1);
    const FontResolver fonts = [&](std::uint32_t) {
        return FontCascade{{face}, {GlyphFont{"Fuzz", 0, 400, false, {}}}};
    };
    FuzzPlatform host;
    try {
        if (mode & 0x40) {
            const auto scene = bookcore::epub::layout_fixed_page(source, "fuzz.xhtml", "application/xhtml+xml", host);
            if (!(scene.width > 0 && scene.height > 0)) invariant("fixed page without a size");
        } else if (mode & 0x10) {
            // Page by page, resuming from a checkpoint after each page.
            std::deque<FuzzPlatform> hosts;
            PageCursor cursor(source, "fuzz.xhtml", width, height, host, fonts);
            for (std::size_t pages = 0; !cursor.done(); ++pages) {
                if (pages >= 4096) return 0;
                if (!cursor.next() && !cursor.done()) invariant("no page and not done");
                if (cursor.done() || pages > 8) continue;
                const auto saved = cursor.checkpoint("fuzz");
                auto& other = hosts.emplace_back();  // the cursor keeps using it
                PageCursor resumed(source, "fuzz.xhtml", width, height, other, fonts);
                resumed.restore(saved, "fuzz");
                if (resumed.checkpoint("fuzz") != saved) invariant("a restored checkpoint differs");
                cursor = std::move(resumed);
            }
        } else {
            bookcore::reader::Options options;
            options.fonts = [&](std::uint32_t id, const Scene&) { return fonts(id); };
            if (mode & 0x20) options.styles = "html{writing-mode:vertical-rl}";
            options.continuous = mode & 0x80;
            const auto page = bookcore::reader::layout(source, "fuzz.xhtml", width, height, host, options);
            check_pages(page.scene, height);
        }
    } catch (const std::length_error&) {
        // A budget. Everything else has to be laid out.
    } catch (const std::exception& error) {
        if (std::getenv("READER_FUZZ_STRICT")) invariant(error.what());
    }
    return 0;
}
