// Standalone host. Build with the package importer, without the ReaderCore tree.
#include "book/core/html_renderer.h"
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"
#include "book/core/reader_core_c.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
using namespace bookcore::html;

static void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct RecordingCanvas final : PageCanvas {
    int fragments{}, closed{}, clips{}, images{}, text{}, lines{}, marks{};
    void begin(const Box& clip, const Box& dst, const Box& src) override {
        check(clip.width > 0 && dst.height > 0 && src.height > 0, "empty fragment");
        ++fragments;
    }
    void draw(const Scene&, const Command& cmd, float) override {
        switch (cmd.kind) {
            case CommandKind::Clip: ++clips; break;
            case CommandKind::Image: ++images; break;
            case CommandKind::Text: ++text; break;
            case CommandKind::TextDecoration: ++lines; break;
            default: break;
        }
    }
    void highlight(const Box&) override { ++marks; }
    void end() override { ++closed; }
};

struct Images final : PaintResources {
    bookcore::svg::Raster raster(const std::string&, int, int, const bookcore::svg::FontLoader&,
                                 bookcore::svg::Size) const override {
        return {2, 2, std::vector<std::uint32_t>(4, 0xff009944)};
    }
};

static Scene layout(const char* file, const char* key, rc_quote_t& quote) {
    std::ifstream input(file, std::ios::binary);
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input), {}};
    check(!bytes.empty(), "cannot read font");
    char error[256]{};
    auto fonts = std::unique_ptr<rc_font_bundle_t, decltype(&rc_font_bundle_destroy)>(
        rc_font_bundle_create(), rc_font_bundle_destroy);
    check(rc_font_bundle_add_memory(fonts.get(), bytes.data(), bytes.size(), key, error, sizeof(error)) == RC_OK, error);
    std::string html = "<style>body,p{margin:0;font-size:20px}p{text-decoration:underline}</style>"
                       "<p>Reading</p><p>Anchor</p>";
    for (int i = 0; i < 18; ++i) html += "<p>Reading</p>";
    auto opt = rc_layout_options_default(240, 180);
    opt.engine = RC_ENGINE_RICH;
    rc_layout_session_t* raw{};
    check(rc_layout_create(html.data(), html.size(), nullptr, fonts.get(), &opt, &raw, error, sizeof(error)) == RC_OK, error);
    const std::unique_ptr<rc_layout_session_t, decltype(&rc_layout_destroy)> session(raw, rc_layout_destroy);
    fonts.reset();
    check(rc_layout_page_count(raw) >= 2, "missing second page");
    if (!quote.exact) {
        check(rc_layout_capture_quote(raw, "Anchor", 0, &quote, error, sizeof(error)) == RC_OK, error);
    } else {
        int matched{};
        check(rc_layout_verify_quote(raw, quote.exact, quote.prefix, quote.suffix, &matched, error, sizeof(error)) == RC_OK, error);
        check(matched, "anchor lost after font change");
    }
    uint8_t* data{};
    size_t size{};
    check(rc_layout_serialize_scene(raw, &data, &size, error, sizeof(error)) == RC_OK, error);
    const std::unique_ptr<uint8_t, decltype(&rc_free)> buffer(data, rc_free);
    auto scene = deserialize_scene({data, size});
    for (size_t offset : {size_t(8), size - 1}) {
        data[offset] ^= 1;
        bool rejected = false;
        try { (void)deserialize_scene({data, size}); }
        catch (const std::invalid_argument& e) {
            rejected = std::string(e.what()).find(offset == 8 ? "version" : "checksum") != std::string::npos;
        }
        check(rejected, "corrupt scene accepted or wrong diagnostic");
        data[offset] ^= 1;
    }
    return scene;
}

int main(int argc, char** argv) try {
    check(argc >= 3, "usage: reader_sdk_demo font1 font2 [page.png]");
    check(rc_abi_version() == RC_ABI_VERSION && (rc_features() & RC_FEATURE_FONT_STYLES), "unsupported SDK");
    rc_quote_t quote{};
    auto first = layout(argv[1], "first", quote);
    auto scene = layout(argv[2], "second", quote);
    rc_quote_free(&quote);
    const auto source = [](const Scene& s) {
        for (const auto& c : s.commands)
            if (c.shaped_text && !c.shaped_text->runs.empty()) return c.shaped_text->runs.front().font.source;
        throw std::runtime_error("missing shaped run");
    };
    check(source(first) == "first" && source(scene) == "second", "font change ignored");
    const SceneTextIndex index(scene);
    auto hit = index.text_occurrence("Anchor", 0);
    check(hit && !index.selection_geometry(hit->start, hit->end).empty(), "no selection");
    PaginationConfig cfg{};
    cfg.viewport_height = 180;
    auto pages = paginate_continuous_scene(scene, cfg);
    check(pages.size() > 1, "pagination failed");
    // Inject a known clipped swatch into the page margin to verify the replay contract.
    Command clip{}, image{}, restore{};
    clip.kind = CommandKind::Clip;
    clip.box = {200, 10, 12, 12};
    image.kind = CommandKind::Image;
    image.box = {190, 5, 40, 30};
    image.text = "swatch";
    restore.kind = CommandKind::Restore;
    scene.commands.insert(scene.commands.end(), {clip, image, restore});
    std::ifstream file(argv[2], std::ios::binary);
    MemoryPaintFonts fonts;
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    fonts.add("second", bytes);
    // Exercise the C11 glyph-cache mutex on the target libc, including repeated glyphs.
    const auto svg = bookcore::svg::render(
        R"(<svg xmlns="http://www.w3.org/2000/svg" width="160" height="50"><text x="2" y="35" font-family="Body" font-size="30">Book</text></svg>)",
        160, 50, {}, [&](const std::string&, bool, bool) { return bookcore::svg::Font{"", 0, bytes}; });
    check(std::any_of(svg.pixels.begin(), svg.pixels.end(), [](auto p) { return p >> 24; }), "missing SVG text");
    Images images;
    for (int i = 0; i < 2; ++i) {
        const auto page = compose_page(scene, pages[i], cfg);
        RecordingCanvas canvas;
        const std::vector<Box> marks{{1, 1, 2, 2}};
        replay_page(scene, page, canvas, marks);
        check(canvas.fragments && canvas.fragments == canvas.closed && canvas.text && canvas.marks, "incomplete replay");
        Painter painter(240, 180, images, fonts);
        painter.paint(scene, page, marks);
        auto raster = painter.pixels();
        check(raster.pixels.size() == 240 * 180 && painter.warnings().empty(), "paint failed");
        check(std::count(raster.pixels.begin(), raster.pixels.end(), 0xff000000u) > 10, "missing text ink");
        if (!i) {
            check(canvas.clips && canvas.images && canvas.lines, "missing clip/image/decoration");
            check(raster.pixels[15 * 240 + 205] == 0xff009944 && raster.pixels[15 * 240 + 220] == 0xffffffff,
                  "image clip mismatch");
            if (argc > 3) painter.write_png(argv[3]);
        } else check(!canvas.images, "first-page image leaked");
    }
    std::cout << "SDK OK: two fonts, quote recovery, selection, " << pages.size()
              << " pages, two canvases, corrupt cache rejection\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "SDK failed: " << e.what() << '\n';
    return 1;
}
