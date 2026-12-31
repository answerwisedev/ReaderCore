#if defined(NDEBUG)
#error "BookCore scene-cache tests require active assertions in optimized builds"
#endif

#include "book/core/html_scene_cache.h"
#include "book/core/html_interaction.h"
#include "book/core/html_reading.h"
#include "book/core/svg.h"
#include "book/core/reader.h"
#include "book/core/text_engine.h"
#include "../src/html_text.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
std::vector<std::uint8_t> math_font;

template<class Function>
bool rejects(Function&& function) {
    try { function(); }
    catch (const std::invalid_argument&) { return true; }
    return false;
}

// Exercise decoder validation independently of the outer checksum.
void resign(std::vector<std::uint8_t>& bytes) {
    std::uint64_t digest = 14695981039346656037ULL;
    for (std::size_t i = 24; i < bytes.size(); ++i) {
        digest ^= bytes[i];
        digest *= 1099511628211ULL;
    }
    for (unsigned i = 0; i < 8; ++i)
        bytes[16 + i] = static_cast<std::uint8_t>(digest >> (i * 8));
}

// Fixed pages and first screens go through the one reader entry.
bookcore::html::Scene layout_fixed(const std::string& html, const std::string& path, float width, float height,
                                   bookcore::html::Platform& platform, const std::string& language) {
    bookcore::reader::Options options;
    options.fixed_media = "application/xhtml+xml";
    options.language = language;
    return bookcore::reader::layout(html, path, width, height, platform, options).scene;
}
bookcore::html::Scene layout_staged(const std::string& html, const std::string& path, float width, float height,
                                    bookcore::html::Platform& platform, float top, float bottom,
                                    std::function<void(const bookcore::html::Scene&)> preview,
                                    bookcore::html::LayoutStageCallback stage = {}) {
    bookcore::reader::Options options;
    options.top = top;
    options.bottom = bottom;
    options.continuous = true;
    options.preview = std::move(preview);
    options.stage = std::move(stage);
    return bookcore::reader::layout(html, path, width, height, platform, options).scene;
}

// The host measures the text; a formula is set with the given face.
bookcore::html::Scene layout_math(const std::string& html, const std::string& path, float width, float height,
                                  bookcore::html::Platform& platform) {
    static bookcore::text::TextEngine engine;
    static const auto face = engine.load_font(math_font);
    bookcore::reader::Options options;
    options.fonts = [](std::uint32_t, const bookcore::html::Scene&) {
        return bookcore::html::FontCascade{{face}, {bookcore::html::GlyphFont{"test", 0, 400, false, {}}}};
    };
    return bookcore::reader::layout(html, path, width, height, platform, options).scene;
}

void svg_viewport() {
    using namespace bookcore::html;
    namespace svg = bookcore::svg;
    Scene scene;
    scene.width = 80;
    scene.height = 40;
    scene.fragmentation_breaks = {{0, FragmentationRule::Allow}, {40, FragmentationRule::Allow}};
    // No viewBox. Absolute lengths and percentages both refer to the
    // replaced-element box, regardless of the original or output size.
    scene.svgs.push_back({"inline-svg:0", R"(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100">
        <rect x="10" y="6" width="20" height="12" fill="#ff0000"/>
        <rect x="50%" y="50%" width="40%" height="40%" fill="#0000ff"/>
        </svg>)", "EPUB/p.xhtml"});
    auto& image = scene.commands.emplace_back();
    image.kind = CommandKind::Svg;
    image.box = {0, 0, scene.width, scene.height};
    image.text = scene.svgs.front().key;
    const auto cached = deserialize_scene(serialize_scene(scene));
    const auto& source = cached.svgs.at(0).source;
    const auto& box = cached.commands.at(0).box;
    const svg::Size viewport{box.width, box.height};
    for (const int width : {40, 80, 160}) {
        const int height = width / 2;
        const auto raster = svg::render(source, width, height, {}, {}, viewport);
        assert(raster.width == width && raster.height == height);
        const auto sample = [&](int x, int y) {
            return raster.pixels.at((y * height / 40) * width + (x * width / 80));
        };
        assert(sample(20, 10) == 0xffff0000);
        assert(sample(34, 10) == 0);
        assert(sample(50, 30) == 0xff0000ff);
        assert(sample(76, 30) == 0);
    }
    // Without a viewport a drawing keeps its own size and fills a dense screen.
    const std::string plain = R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="40"><rect width="80" height="40" fill="#0a0"/></svg>)";
    for (const int scale : {1, 3}) {
        const auto dense = svg::render(plain, 80 * scale, 40 * scale, {});
        assert(std::all_of(dense.pixels.begin(), dense.pixels.end(), [](auto p) { return p == 0xff00aa00; }));
    }
    // A viewBox decides for itself, and a percentage needs the viewport.
    const std::string boxed = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 80 40"><rect width="80" height="40"/></svg>)";
    assert(svg::render(boxed, 120, 80, {}).pixels == svg::render(boxed, 120, 80, {}, {}, {120, 80}).pixels);
    const std::string wide = R"(<svg xmlns="http://www.w3.org/2000/svg" width="100%" height="100%"><rect width="50%" height="50%"/></svg>)";
    assert(svg::render(wide, 120, 80, {}).pixels == svg::render(wide, 120, 80, {}, {}, {120, 80}).pixels);
    assert(rejects([&] { svg::render(source, 80, 40, {}, {}, {0, 40}); }));
    assert(rejects([&] { svg::render(source, 80, 40, {}, {}, {80, std::numeric_limits<float>::infinity()}); }));
}

void large_svg_picture() {
    namespace svg = bookcore::svg;
    // A 1600 x 2400 cover: red above, blue below.
    const auto load = [](const std::string&) {
        svg::Raster cover{1600, 2400, std::vector<std::uint32_t>(1600 * 2400, 0xffff0000)};
        std::fill(cover.pixels.begin() + 1600 * 1200, cover.pixels.end(), 0xff0000ff);
        return cover;
    };
    const auto raster = svg::render(R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1600 2400"
        xmlns:xlink="http://www.w3.org/1999/xlink" width="100%" height="100%">
        <image width="1600" height="2400" xlink:href="cover.png"/></svg>)", 160, 240, load);
    assert(raster.pixels.at(2 * 160 + 2) == 0xffff0000 && raster.pixels.at(118 * 160 + 157) == 0xffff0000);
    assert(raster.pixels.at(122 * 160 + 2) == 0xff0000ff && raster.pixels.at(237 * 160 + 157) == 0xff0000ff);
}

void svg_line_bounds() {
    namespace svg = bookcore::svg;
    const std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="60">
        <g stroke="black" stroke-width="2">
          <line id="a" x1="10" y1="15" x2="70" y2="45"/>
          <line id="b" x1="70" y1="15" x2="10" y2="45"/>
          <line id="c" x1="10" y1="45" x2="70" y2="15"/>
          <line id="d" x1="70" y1="45" x2="10" y2="15"/>
          <line id="h" x1="70" y1="15" x2="10" y2="15"/>
          <line id="v" x1="10" y1="45" x2="10" y2="15"/>
        </g></svg>)";
    constexpr std::string_view ids[] = {"a", "b", "c", "d", "h", "v"};
    const auto boxes = svg::element_bounds(source, {80, 60}, ids);
    assert(boxes.size() == 6);
    const auto& first = boxes[0];
    assert(first.x <= 10 && first.y <= 15 && first.width >= 60 && first.height >= 30);
    for (int i = 1; i < 4; ++i) {
        const auto& b = boxes[i];
        assert(b.x == first.x && b.y == first.y && b.width == first.width && b.height == first.height);
    }
    assert(boxes[4].width >= 60 && boxes[4].height > 0);
    assert(boxes[5].height >= 30 && boxes[5].width > 0);
    // A reversed line with group compositing inside a paint server also
    // requests its paint bounds, even without any fragment lookup.
    const std::string pattern = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="80" height="60">
        <defs><pattern id="p" viewBox="0 0 10 10" width="25%" height="25%">
          <line x1="10" y1="0" x2="0" y2="10" stroke="black" opacity=".5"/>
        </pattern></defs><rect width="80" height="60" fill="url(#p)"/></svg>)svg";
    const auto raster = svg::render(pattern, 80, 60, {});
    assert(std::any_of(raster.pixels.begin(), raster.pixels.end(), [](auto p) { return p != 0; }));
}

void column_fragments() {
    using namespace bookcore::html;
    Scene scene;
    scene.width = 200;
    scene.height = 300;
    scene.fragmentation_breaks = {{0, FragmentationRule::Allow}, {100, FragmentationRule::Force},
                                  {200, FragmentationRule::Force}, {300, FragmentationRule::Allow}};
    const auto paint = [&](float x, float y, float w = 8, float h = 8) {
        auto& cmd = scene.commands.emplace_back();
        cmd.kind = CommandKind::Fill;
        cmd.box = {x, y, w, h};
        cmd.color = 0xff000000;
    };
    paint(0, 0, 200, 100); // page background, outside the ranges
    paint(5, 10); paint(5, 75);
    paint(99, 0, 2, 100); // separator
    paint(105, 10); paint(105, 79);
    paint(108, 130); paint(8, 135);
    paint(5, 220); paint(20, 260); paint(75, 275);
    scene.column_fragments = {
        {0, 0, 1, 3, {0, 0, 95, 100}, 90},
        {0, 1, 4, 6, {105, 0, 95, 100}, 90},
        {1, 0, 6, 7, {105, 100, 95, 100}, 42},
        {1, 1, 7, 8, {0, 100, 95, 100}, 44},
        {2, 0, 8, 9, {0, 200, 200, 50}, 15, true},
        {2, 1, 9, 11, {0, 250, 200, 50}, 87, true},
    };
    const auto bytes = serialize_scene(scene);
    const auto cached = deserialize_scene(bytes);
    assert(serialize_scene(cached) == bytes);
    const SceneWindowIndex windows(cached);
    const auto upper = windows.project(0, 25);
    assert(upper.commands.size() == 4 && upper.column_fragments.size() == 2);
    assert(upper.column_fragments[0].command_begin == 1 && upper.column_fragments[0].command_end == 2);
    assert(upper.column_fragments[1].command_begin == 3 && upper.column_fragments[1].command_end == 4);
    assert(windows.project(35, 65).column_fragments.empty());
    const auto lower = project_scene_window(cached, 250, 300);
    assert(lower.commands.size() == 2 && lower.column_fragments.size() == 1);
    const auto& part = lower.column_fragments.front();
    assert(part.page == 2 && part.column == 1 && part.vertical && part.used == 87);
    assert(part.bounds == scene.column_fragments.back().bounds);
    assert(part.command_begin == 0 && part.command_end == 2);
    const auto partial = project_scene_window(lower, 273, 290);
    assert(partial.column_fragments.size() == 1 && partial.column_fragments[0].command_end == 1);
    assert(serialize_scene(deserialize_scene(serialize_scene(partial))) == serialize_scene(partial));
    assert(serialize_scene(cached) == bytes);

    const auto invalid = [&](auto mutate) {
        auto bad = scene;
        mutate(bad.column_fragments);
        assert(rejects([&] { (void)serialize_scene(bad); }));
        assert(rejects([&] { (void)project_scene_window(bad, 0, 50); }));
    };
    invalid([](auto& f) { f[0].command_end = f[0].command_begin; });
    invalid([](auto& f) { f[1].command_begin = f[0].command_end - 1; });
    invalid([](auto& f) { f.back().command_end = 12; });
    invalid([](auto& f) { f[1].column = 0; });
    invalid([](auto& f) { f[1].column = 64; });
    invalid([](auto& f) { f.back().page = UINT32_MAX; });
    invalid([](auto& f) { f[2].page = 0; });
    invalid([](auto& f) { f[1].bounds.x = 94; });
    invalid([](auto& f) { f[3].bounds.x = 12; });
    invalid([](auto& f) { f[5].bounds.y = 249; });
    invalid([](auto& f) { f[5].vertical = false; });
    invalid([](auto& f) { f[0].bounds.width = 0; });
    invalid([](auto& f) { f[0].bounds.height = 101; });
    invalid([](auto& f) { f[2].bounds.y = 99; });
    invalid([](auto& f) { f[0].bounds.x = -1; });
    invalid([](auto& f) { f[1].bounds.width = 96; });
    invalid([](auto& f) { f[0].used = -1; });
    invalid([](auto& f) { f[0].used = 101; });
    invalid([](auto& f) { f[5].used = 201; });
    invalid([](auto& f) { f[0].used = std::numeric_limits<float>::infinity(); });
    invalid([](auto& f) { f[1].bounds.y = std::numeric_limits<float>::quiet_NaN(); });

    auto rounded = scene;
    rounded.column_fragments[0].used = std::nextafter(100.f, 101.f);
    rounded.column_fragments[4].bounds.height = std::nextafter(50.f, 51.f);
    rounded.column_fragments.back().used = std::nextafter(200.f, 201.f);
    rounded.column_fragments.back().column = 63;
    (void)deserialize_scene(serialize_scene(rounded));

    // Version 33 appends a count and 37 bytes per track. Damage the last
    // track's index, command range and orientation in separate payloads.
    for (const auto [offset, value] : {std::pair{4, 64}, {8, 8}, {12, 12}, {36, 2}}) {
        auto bad = bytes;
        bad[bad.size() - 37 + offset] = static_cast<std::uint8_t>(value);
        resign(bad);
        assert(rejects([&] { (void)deserialize_scene(bad); }));
    }
}

void math_expressions() {
    using namespace bookcore::html;
    using Role = MathRole;
    Scene scene;
    scene.width = 200;
    scene.height = 300;
    scene.fragmentation_breaks = {{0, FragmentationRule::Allow}, {100, FragmentationRule::Force},
                                  {200, FragmentationRule::Force}, {300, FragmentationRule::Allow}};
    scene.fonts.push_back({1, {"serif"}, 16});
    const auto paint = [&](CommandKind kind, Box box, std::string text = "", std::uint32_t node = 0) {
        auto& command = scene.commands.emplace_back();
        command.kind = kind;
        command.box = box;
        if (kind == CommandKind::Text) {
            command.font = 1;
            command.text = text;
            command.text_baseline = box.y + box.height;
        }
        if (node) {
            scene.text_nodes.push_back({node, text});
            command.text_node = node;
            command.source_end = static_cast<std::uint32_t>(text.size());
        }
    };
    paint(CommandKind::Fill, {0, 5, 80, 1});
    paint(CommandKind::Clip, {0, 10, 90, 80});
    paint(CommandKind::Fill, {10, 50, 20, 1});
    paint(CommandKind::Text, {12, 30, 8, 10}, "π", 1);
    paint(CommandKind::Text, {12, 60, 8, 10}, "4", 2);
    paint(CommandKind::Restore, {});
    paint(CommandKind::Text, {20, 110, 10, 32}, "√");
    paint(CommandKind::Fill, {30, 110, 12, 1});
    paint(CommandKind::Text, {30, 120, 9, 16}, "8", 4);
    paint(CommandKind::Text, {15, 104, 5, 6}, "3", 5);
    paint(CommandKind::Text, {10, 240, 9, 16}, "x", 7);
    scene.column_fragments = {{0, 0, 1, 6, {0, 0, 200, 100}, 80},
                            {1, 0, 6, 10, {0, 100, 200, 100}, 42},
                            {2, 0, 10, 11, {0, 200, 200, 100}, 56}};
    scene.math = {
        {"one quarter of pi", true, true, {
            {Role::Formula, 0, 2, 5, {10, 30, 20, 40}, 53, "eq"},
            {Role::Fraction, 1, 2, 5, {10, 30, 20, 40}, 53, "frac"},
            {Role::Identifier, 2, 3, 4, {12, 30, 8, 10}, 40, "num"},
            {Role::Number, 2, 4, 5, {12, 60, 8, 10}, 70, "den"}}},
        {"cube root", false, true, {
            {Role::Formula, 0, 6, 10, {15, 104, 27, 38}, 136, "root"},
            {Role::Root, 1, 6, 10, {15, 104, 27, 38}, 136, ""},
            {Role::Number, 2, 8, 9, {30, 120, 9, 16}, 136, ""},
            {Role::Number, 2, 9, 10, {15, 104, 5, 6}, 110, ""}}},
        {"matrix", false, false, {
            {Role::Formula, 0, 10, 11, {10, 240, 9, 16}, 256, ""},
            {Role::Matrix, 1, 10, 11, {10, 240, 9, 16}, 256, ""},
            {Role::MatrixRow, 2, 10, 11, {10, 240, 9, 16}, 256, ""},
            {Role::MatrixCell, 3, 10, 11, {10, 240, 9, 16}, 256, ""},
            {Role::Identifier, 4, 10, 11, {10, 240, 9, 16}, 256, ""}}},
    };
    scene.math[1].scale = .625f;
    const auto bytes = serialize_scene(scene);
    const auto cached = deserialize_scene(bytes);
    assert(serialize_scene(cached) == bytes);
    const SceneWindowIndex index(cached);
    assert(index.candidate_command_count(50, 51) == 3);
    const auto rule = index.project(50, 51);
    assert(rule.commands.size() == 5 && rule.math.size() == 1 && rule.text_nodes.size() == 2);
    assert(rule.commands.front().kind == CommandKind::Clip && rule.commands.back().kind == CommandKind::Restore);
    assert(rule.math[0].display && rule.math[0].math_font && rule.math[0].alt_text == "one quarter of pi");
    assert(rule.math[0].nodes[0].command_begin == 1 && rule.math[0].nodes[0].command_end == 4);
    assert(rule.math[0].nodes[3].command_begin == 3 && rule.math[0].nodes[3].id == "den");
    assert(rule.column_fragments[0].command_begin == 0 && rule.column_fragments[0].command_end == 5);
    assert(serialize_scene(project_scene_window(rule, 30, 31)) == serialize_scene(rule));
    const auto root = index.project(105, 106);
    assert(root.math.size() == 1 && root.math[0].scale == .625f &&
           root.commands.size() == 4 && root.commands[0].text == "√");
    assert(root.math[0].nodes[2].command_begin == 2 && root.math[0].nodes[3].command_begin == 3);
    assert(root.column_fragments[0].page == 1 && root.column_fragments[0].command_end == 4);
    const auto both = index.project(69, 106);
    assert(both.math.size() == 2 && both.math[1].nodes[0].command_begin == 5);
    assert(serialize_scene(deserialize_scene(serialize_scene(both))) == serialize_scene(both));
    assert(index.project(150, 225).math.empty() && serialize_scene(cached) == bytes);

    const auto invalid = [&](auto mutate) {
        auto bad = scene;
        mutate(bad);
        assert(rejects([&] { (void)serialize_scene(bad); }));
        assert(rejects([&] { (void)project_scene_window(bad, 0, 50); }));
    };
    invalid([](auto& s) { s.math[0].nodes.clear(); });
    for (float scale : {0.f, -1.f, std::nextafter(1.f, 2.f), std::numeric_limits<float>::quiet_NaN()})
        invalid([&](auto& s) { s.math[0].scale = scale; });
    invalid([](auto& s) { s.math[0].nodes[1].role = Role::SubSup; });
    invalid([](auto& s) { s.math[0].nodes[3].parent = 3; });
    invalid([](auto& s) { s.math[0].nodes[2].command_end = 5; });
    invalid([](auto& s) { s.math[0].nodes[2].bounds.x = 90; });
    invalid([](auto& s) { s.math[0].nodes[3].baseline = 80; });
    invalid([](auto& s) { s.math[1].nodes[0].command_begin = 4; });
    invalid([](auto& s) { s.math[1].nodes[2].command_begin = 9; });
    invalid([](auto& s) { s.math[1].nodes[3].command_end = 12; });
    invalid([](auto& s) { s.math[2].nodes[3].role = Role::Row; });
    invalid([](auto& s) { s.math[2].nodes.back().role = static_cast<Role>(255); });
    invalid([](auto& s) { s.commands[3].source_end = 1; });
    invalid([](auto& s) { s.commands[3].text_node = 0; });
    invalid([](auto& s) { s.commands[3].kind = CommandKind::Fill; });
    invalid([](auto& s) { s.commands[6].text = "x"; });
    invalid([](auto& s) { s.commands[7].kind = CommandKind::Text; });
    invalid([](auto& s) { s.column_fragments[0].command_end = 4; });
    invalid([](auto& s) { s.math[0].alt_text.resize(65537); });
    invalid([](auto& s) { s.math[0].nodes.resize(4097); });
    invalid([](auto& s) {
        auto& tree = s.math[2].nodes;
        tree.resize(1);
        for (unsigned i = 1; i <= 64; ++i)
            tree.push_back({i == 64 ? Role::Identifier : Role::Row, i, 10, 11, {10, 240, 9, 16}, 256, ""});
    });
    auto rounded = scene;
    rounded.math[0].nodes[3].baseline = std::nextafter(70.f, 71.f);
    (void)deserialize_scene(serialize_scene(rounded));
    auto plain = scene;
    plain.math.clear();
    const auto before = serialize_scene(plain);
    assert(std::equal(before.begin() + 24, before.end(), bytes.begin() + 24));
    auto bad_scale = bytes;
    const auto first_scale = before.size() + 4 + 4 + scene.math[0].alt_text.size() + 2;
    std::fill_n(bad_scale.begin() + first_scale, 4, 0);
    resign(bad_scale);
    assert(rejects([&] { (void)deserialize_scene(bad_scale); }));
    // Independently resign malformed payloads to reach the tree decoder.
    // Each box with an empty id occupies 37 bytes in the extension.
    for (const auto [offset, value] : {std::pair{0, 255}, {1, 3}, {5, 11}, {9, 12}, {33, 1}}) {
        auto bad = bytes;
        bad[bad.size() - 37 + offset] = static_cast<std::uint8_t>(value);
        resign(bad);
        assert(rejects([&] { (void)deserialize_scene(bad); }));
    }
    auto bad_count = bytes;
    bad_count[before.size()] = 0;
    resign(bad_count);
    assert(rejects([&] { (void)deserialize_scene(bad_count); }));

    // With both suffixes the reading order follows the last math box.
    // A window without a formula still has chapter-level math alternatives.
    auto order = std::make_shared<ReadingOrder>();
    order->nodes = {{ReadingRole::Document, 0, 0, "", "", "", ""},
                    {ReadingRole::Math, 1, 0, "eq", "", "one quarter of pi", ""}};
    scene.reading_order = order;
    const auto extended = serialize_scene(scene);
    assert(std::equal(bytes.begin() + 24, bytes.end(), extended.begin() + 24));
    const auto rich = deserialize_scene(extended);
    assert(rich.math.size() == 3 && rich.reading_order && *rich.reading_order == *order);
    const auto empty = project_scene_window(rich, 150, 225);
    assert(empty.math.empty() && empty.commands.empty() && empty.reading_order == rich.reading_order);
    assert(serialize_scene(rich) == extended);
    const auto copy = deserialize_scene(serialize_scene(empty));
    assert(copy.reading_order && *copy.reading_order == *order);
    assert(copy.text_nodes.size() == scene.text_nodes.size());
}

void reading_order_cache() {
    using namespace bookcore::html;
    using Role = ReadingRole;
    Scene scene;
    scene.width = 120;
    scene.height = 200;
    scene.fragmentation_breaks = {{0, FragmentationRule::Allow}, {200, FragmentationRule::Allow}};
    scene.fonts.push_back({1, {"serif"}, 16});
    scene.text_nodes = {{3, "π", 10, 12}, {7, "\n", 19, 20}, {9, "Return", 54, 60}};
    for (const auto i : {0, 2}) {
        auto& cmd = scene.commands.emplace_back();
        cmd.kind = CommandKind::Text;
        cmd.box = {4, i ? 148.f : 18.f, 64, 20};
        cmd.text = scene.text_nodes[i].text;
        cmd.font = 1;
        cmd.text_node = scene.text_nodes[i].id;
        cmd.source_end = static_cast<std::uint32_t>(cmd.text.size());
        cmd.text_baseline = cmd.box.y + 16;
    }
    const auto bare = serialize_scene(scene);
    scene.reading_order = std::make_shared<ReadingOrder>();
    assert(serialize_scene(scene) == bare && !deserialize_scene(bare).reading_order);
    assert(project_scene_window(scene, 12, 35).text_nodes.size() == 1);
    ReadingOrder order;
    order.nodes = {{Role::Document, 0, 0, "doc", "en", "Atlas", ""},
                   {Role::Heading, 1, 2, "first", "el", "", ""},
                   {Role::Text, 2, 0, "", "", "", "", {{3, 0}, {3, 2}}},
                   {Role::Link, 1, 0, "back", "en", "", "#first"},
                   {Role::Text, 4, 0, "", "", "", "", {{9, 0}, {9, 6}}}};
    scene.reading_order = std::make_shared<ReadingOrder>(order);
    const auto bytes = serialize_scene(scene);
    assert(std::equal(bare.begin() + 24, bare.end(), bytes.begin() + 24));
    const auto cached = deserialize_scene(bytes);
    assert(cached.reading_order && *cached.reading_order == order && serialize_scene(cached) == bytes);
    const SceneWindowIndex index(cached);
    const auto first = index.project(12, 35);
    const auto last = index.project(150, 160);
    const auto blank = project_scene_window(first, 50, 60);
    assert(first.commands.size() == 1 && first.commands.front().text == "π");
    assert(last.commands.size() == 1 && last.commands.front().text == "Return");
    assert(blank.commands.empty());
    for (const auto* window : {&first, &last, &blank}) {
        assert(window->reading_order == cached.reading_order);
        const auto replay = deserialize_scene(serialize_scene(*window));
        assert(replay.reading_order && *replay.reading_order == order);
        const ReadingIndex reading(replay);
        assert(reading.ranges(2) == std::vector<TextRange>{order.nodes[2].source});
        assert(reading.ranges(4) == std::vector<TextRange>{order.nodes[4].source});
        // The link starts outside the heading and needs a block separator.
        assert((reading.sequence() == std::vector<ReadingStep>{{3, "π", ""}, {5, "Return", "\n"}}));
        assert(reading.highlights(2).empty() == (window != &first));
        assert(reading.highlights(4).empty() == (window != &last));
        assert(replay.text_nodes.size() == scene.text_nodes.size());
        for (std::size_t i = 0; i < scene.text_nodes.size(); ++i) {
            const auto& a = scene.text_nodes[i];
            const auto& b = replay.text_nodes[i];
            assert(a.id == b.id && a.text == b.text);
            assert(a.html_source_begin == b.html_source_begin && a.html_source_end == b.html_source_end);
        }
    }

    const auto invalid = [&](auto change) {
        auto copy = scene;
        auto bad = std::make_shared<ReadingOrder>(order);
        change(bad->nodes);
        copy.reading_order = bad;
        assert(rejects([&] { (void)serialize_scene(copy); }));
        assert(rejects([&] { (void)project_scene_window(copy, 12, 35); }));
    };
    invalid([](auto& n) { n[2].source.end.offset = 1; });  // inside a UTF-8 scalar
    invalid([](auto& n) { n[3].parent = 4; });
    invalid([](auto& n) { n[4].source.start.node = 8; });
    invalid([](auto& n) { n[0].source = n[2].source; });
    invalid([](auto& n) { n[0].language.resize(max_reading_language + 1, 'x'); });
    invalid([](auto& n) { n[3].href.resize(max_reading_field + 1, 'x'); });

    // The tree-only trailer starts with a zero math count and a nonzero
    // node count. Re-sign each malformed input to exercise the inner decoder.
    const auto damage = [&](auto change) {
        auto bad = bytes;
        change(bad);
        const auto size = static_cast<std::uint32_t>(bad.size() - 24);
        for (unsigned i = 0; i < 4; ++i)
            bad[12 + i] = static_cast<std::uint8_t>(size >> (i * 8));
        resign(bad);
        assert(rejects([&] { (void)deserialize_scene(bad); }));
    };
    const auto start = bare.size();
    const auto root = start + 8;
    assert(bytes[start] == 0 && bytes[start + 4] == order.nodes.size());
    damage([&](auto& b) { b.resize(start + 4); });  // standalone zero math count
    damage([&](auto& b) { b[start + 4] = 0; });
    damage([&](auto& b) { b[start + 6] = 8; });     // node count over budget
    damage([&](auto& b) { b[start + 5] = 1; });     // cannot fit the declared nodes
    damage([&](auto& b) { b[root] = 255; });
    damage([&](auto& b) { b[root + 1] = 1; });      // root points to itself
    damage([&](auto& b) { b[root + 5] = 1; });      // only headings have levels
    damage([&](auto& b) { b[root + 11] = 1; });     // id length 65539
    damage([&](auto& b) { b[root + 16] = 129; });   // language bytes
    damage([](auto& b) { b[b.size() - 8] = 10; });  // unresolved text source
    damage([](auto& b) { b[b.size() - 4] = 7; });   // byte beyond end
    damage([](auto& b) { b.pop_back(); });
    damage([](auto& b) { b.push_back(0); });
}

class ReplayPlatform : public bookcore::html::Platform {
public:
    std::uint32_t next_id = 100;
    std::vector<bookcore::html::FontFace> faces;
    std::vector<bookcore::html::FontFeature> rebound_features;
    bool rebound_oblique = false;
    float rebound_angle = 0;
    std::uint8_t rebound_synthesis = bookcore::html::synthesis_all;
    std::vector<std::string> languages;
    std::vector<std::string> measurements;
    int decoration_ink_calls = 0;
    std::vector<bookcore::html::DecorationInkInterval> decoration_ink;
    float advance_per_byte = 0;
    std::vector<bookcore::html::DecorationInkInterval> text_decoration_ink(
        const std::string&, std::uint32_t, const std::string&, const std::string&,
        const std::string&, bool, float, float) override {
        ++decoration_ink_calls;
        return decoration_ink;
    }
    void set_language(const std::string& language) override { languages.push_back(language); }
    void font_face(const bookcore::html::FontFace& face) override { faces.push_back(face); }
    bookcore::html::Font font(const std::vector<std::string>&, float, int, bool, int, float,
                             const std::vector<bookcore::html::FontFeature>& features) override {
        rebound_features = features;
        return {++next_id, 15, 4, 8, 10};
    }
    bookcore::html::Font font_with_style(const std::vector<std::string>& families, float size,
        int weight, bool italic, int decoration, float spacing,
        const std::vector<bookcore::html::FontFeature>& features, bool oblique, float angle,
        std::uint8_t synthesis) override {
        rebound_oblique = oblique;
        rebound_angle = angle;
        rebound_synthesis = synthesis;
        return font(families, size, weight, italic, decoration, spacing, features);
    }
    float measure(const std::string& text, std::uint32_t) override {
        measurements.push_back(text);
        return static_cast<float>(text.size()) * advance_per_byte;
    }
    std::string resolve(const std::string& value, const std::string&) override { return value; }
    std::string read_css(const std::string&) override { return {}; }
    bookcore::html::Box image_size(const std::string&) override { return {}; }
};

// One cell per scalar, with a deliberately indivisible ffi for whole-word
// advances. This detects incorrect slicing of a ligature at a possible break.
class LanguagePlatform final : public ReplayPlatform {
public:
    using Observation = std::pair<std::string, std::string>;
    std::vector<Observation> measured, shaped;
    float measure(const std::string& text, std::uint32_t) override {
        measured.emplace_back(text, languages.back());
        return glyphs(text).x_advance;
    }
    std::vector<float> measure_advances(const std::string& text,
        const std::vector<std::string>& clusters, std::uint32_t font) override {
        if (text == "office" && clusters == std::vector<std::string>{"of", "fice"}) return {32, 16};
        return Platform::measure_advances(text, clusters, font);
    }
    std::shared_ptr<const bookcore::html::ShapedText> shape(
        const std::string& text, std::uint32_t, const std::string& language) override {
        assert(!languages.empty() && languages.back() == language);
        shaped.emplace_back(text, language);
        return std::make_shared<bookcore::html::ShapedText>(glyphs(text));
    }
private:
    static bookcore::html::ShapedText glyphs(const std::string& text) {
        bookcore::html::ShapedText result;
        result.font_size = 19;
        bookcore::html::PositionedGlyphRun run;
        run.font.source = "test";
        run.source_end = static_cast<std::uint32_t>(text.size());
        for (std::uint32_t start = 0, end = 0; start < text.size(); start = end) {
            ++end;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) ++end;
            const float advance = text.compare(start, end - start, "\xc2\xad") == 0 ? 0.f : 8.f;
            run.glyphs.push_back({1, start, end, result.x_advance, 0, advance, 0});
            result.x_advance += advance;
        }
        result.runs.push_back(std::move(run));
        return result;
    }
};
}

int main(int argc, char** argv) {
    using namespace bookcore::html;
    assert(argc >= 2);
    {
        std::ifstream file(argv[1], std::ios::binary);
        assert(file);
        math_font.assign(std::istreambuf_iterator<char>(file), {});
    }
    svg_viewport();
    large_svg_picture();
    svg_line_bounds();
    column_fragments();
    math_expressions();
    reading_order_cache();

    {
        // Metadata and raw CSS/JS keep their node numbers but cannot produce
        // invisible search hits or slip into a quote spanning two elements.
        ReplayPlatform platform;
        const auto text = "<html><head><title>SecretTitle</title><style>body{color:red}</style></head>"
                          "<body>North<script>SecretScript</script><style>p{color:blue}</style>Bay</body></html>";
        const auto scene = deserialize_scene(serialize_scene(layout(text, "meta.xhtml", 300, 300, platform)));
        SceneTextIndex index(scene);
        assert(index.find_text("color").empty() && index.find_text("Secret").empty());
        const auto hits = index.find_text("NorthBay");
        assert(hits.size() == 1 && hits.front().start.node == 3 && hits.front().end.node == 6);
        assert(index.selected_text(hits.front().start, hits.front().end) == "NorthBay");
        assert(!index.selection_geometry(hits.front().start, hits.front().end).empty());
    }

    {
        // A fraction is a single inline object for line breaking, with two
        // ordinary selectable DOM rows and a currentColor rule for paint.
        struct : ReplayPlatform {
            bool measures_horizontal_text() const override { return true; }
        } platform;
        platform.advance_per_byte = 8;
        const auto formula = "<style>body{margin:0;font:20px/1 serif}mfrac{color:#843c27}</style>"
            "Before <math><mfrac>\n<mn>8</mn><!-- split -->\n<mn>144</mn>\n</mfrac></math> next";
        const auto word = [](const Scene& scene, const std::string& value) -> const Command& {
            const auto it = std::find_if(scene.commands.begin(), scene.commands.end(), [&](const auto& c) {
                return c.kind == CommandKind::Text && c.text == value;
            });
            assert(it != scene.commands.end());
            return *it;
        };
        const auto verify = [&](const Scene& scene, bool wrapped) {
            assert(scene.warnings.empty());
            const auto& numerator = word(scene, "8");
            const auto& denominator = word(scene, "144");
            const auto& before = word(scene, "Before");
            const auto& next = word(scene, "next");
            const auto bar = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) {
                return c.kind == CommandKind::Fill && c.color == 0xff843c27;
            });
            assert(bar != scene.commands.end());
            assert(bar->box.width >= denominator.box.width && bar->box.height > 0);
            assert(numerator.box.y + numerator.box.height < bar->box.y);
            assert(bar->box.y + bar->box.height < denominator.box.y);
            const auto center = [](const Box& box) { return box.x + box.width / 2; };
            // Background edges snap during paint. Check centering in layout
            // coordinates, then verify the painted rule covers both rows.
            assert(std::abs(center(numerator.box) - center(denominator.box)) < .01f);
            assert(bar->box.x <= denominator.box.x);
            assert(bar->box.x + bar->box.width >= denominator.box.x + denominator.box.width);
            assert(numerator.text_node && denominator.text_node > numerator.text_node);
            assert(numerator.source_begin == 0 && numerator.source_end == 1);
            assert(denominator.source_begin == 0 && denominator.source_end == 3);
            assert(!SceneTextIndex(scene).find_text("144").empty());
            // The bar lies on the math axis, above the adjacent baseline and
            // below the top of its lower-case letters.
            assert(bar->box.y + bar->box.height < next.text_baseline && bar->box.y > next.text_baseline - 20);
            assert(next.box.x >= bar->box.x + bar->box.width);
            if (wrapped) assert(before.box.y + before.box.height <= numerator.box.y);
            else assert(before.text_baseline == next.text_baseline);
        };
        const auto wide = layout_math(formula, "fraction.xhtml", 300, 300, platform);
        verify(wide, false);
        verify(deserialize_scene(serialize_scene(wide)), false);
        const auto narrow = layout_math(formula, "fraction.xhtml", 72, 300, platform);
        verify(narrow, true);
        verify(deserialize_scene(serialize_scene(narrow)), true);
        const auto row = layout_math("<math><mfrac><mrow><mi>x</mi><mo>+</mo><mn>2</mn></mrow>"
                                "<mtext>total</mtext></mfrac></math>", "row.xhtml", 300, 300, platform);
        assert(row.warnings.empty());
        assert(word(row, "x").text_baseline == word(row, "2").text_baseline);
        assert(word(row, "+").text_baseline < word(row, "total").text_baseline);
        for (const auto* invalid : {"<msqrt><mn>8</mn></msqrt>", "<mfrac><mn>8</mn></mfrac>",
                                    "<mfrac linethickness='0'><mn>8</mn><mn>1</mn></mfrac>",
                                    "<mfrac><mfrac><mn>8</mn><mn>1</mn></mfrac><mn>2</mn></mfrac>"}) {
            const auto fallback = layout_math(std::string("<math>") + invalid + "</math>",
                                         "unsupported.xhtml", 300, 300, platform);
            // Only a fraction without a denominator is not laid out.
            const bool known = std::string_view(invalid) != "<mfrac><mn>8</mn></mfrac>";
            assert(known ? fallback.warnings.empty() : fallback.warnings.size() == 1 &&
                   fallback.warnings.front().find("MathML") != std::string::npos);
            assert(word(fallback, "8").text_node);
        }
    }

    {
        // A white-on-teal header must retain its group background even though
        // the grid bypasses the normal thead/tbody/tfoot render tree walk.
        for (const int gap : {0, 6}) {
            ReplayPlatform platform;
            const auto scene = layout("<!doctype html><style>body{margin:0}table{width:300px;"
                "border-spacing:" + std::to_string(gap) + "px}thead{background:#194948;color:white}"
                "tbody{background:#a4cce0}tfoot{background:#edc49a}</style>"
                "<table><caption>Log</caption><thead><tr><th>Day</th><th>Time</th></tr></thead>"
                "<tbody><tr><td>Mon</td><td>Noon</td></tr></tbody>"
                "<tfoot><tr><td colspan='2'>End</td></tr></tfoot></table>",
                "Text/log.xhtml", 320, 400, platform);
            const auto fills = [&](std::uint32_t color) {
                std::vector<Box> result;
                for (const auto& command : scene.commands)
                    if (command.kind == CommandKind::Fill && command.color == color)
                        result.push_back(command.box);
                return result;
            };
            const auto header = fills(0xff194948), body = fills(0xffa4cce0), footer = fills(0xffedc49a);
            assert(header.size() == (gap ? 2u : 1u) && body.size() == header.size());
            assert(footer.size() == 1 && header[0].y > 0);
            assert(header[0].y + header[0].height <= body[0].y + .01f);
            assert(body[0].y + body[0].height <= footer[0].y + .01f);
            if (gap) assert(std::abs(header[1].x - header[0].x - header[0].width - gap) < .01f);
            for (const auto& command : scene.commands) {
                if (command.kind != CommandKind::Text || command.text != "Day") continue;
                assert(command.box.y >= header[0].y - .01f);
                assert(command.box.y + command.box.height <= header[0].y + header[0].height + .01f);
            }
        }
    }

    {
        // EPUBs exported for Duokan may place a compatibility icon directly
        // beside a standard player for the exact same audio resource.
        ReplayPlatform platform;
        const std::string legacy = "<audio class='duokan-audio content-speaker' placeholder='speaker.png' "
                                   "style='width:6em;height:40px'><source src='../Audio/0.mp3' "
                                   "type='audio/mpeg'></audio>";
        const std::string standard = "<audio controls src='../Audio/0.mp3'></audio>";
        const auto render = [&](const std::string& html) {
            return layout(html, "Text/music.xhtml", 380, 600, platform);
        };
        for (const auto& pair : {legacy + "\n" + standard, standard + "<!--fallback-->" + legacy}) {
            const auto scene = render(pair + "<p id='song'>Song</p>");
            assert(scene.media_regions.size() == 1);
            assert(scene.media_regions.front().controls);
            const auto control = render(standard + "<p id='song'>Song</p>");
            assert(scene.media_regions == control.media_regions);
            assert(scene.anchors.size() == 1 && control.anchors.size() == 1);
            assert(scene.anchors.front().bounds == control.anchors.front().bounds);
        }
        assert(render(legacy).media_regions.size() == 1);
        assert(render(standard + standard).media_regions.size() == 2);
        assert(render(legacy + "<p>Different positions</p>" + standard).media_regions.size() == 2);
        assert(render(legacy + "<audio controls src='../Audio/1.mp3'></audio>").media_regions.size() == 2);
        for (const auto* hidden : {"display:none", "visibility:hidden"}) {
            const auto scene = render(legacy + "<audio controls style='" + hidden +
                "' src='../Audio/0.mp3'></audio>");
            assert(!scene.media_regions.empty() && !scene.media_regions.front().controls);
        }
        assert(render(legacy + "<audio controls src='../Audio/0.mp3#t=20'></audio>").media_regions.size() == 2);
    }

    {
        // Overflow longhands must retain cascade order, shorthand expansion,
        // hidden/visible semantics and nested source ownership.
        const auto document = [](const std::string& css) {
            return "<style>html,body{margin:0;padding:0}#box{width:180px;height:80px;white-space:nowrap;" + css +
                "}</style><div id='box'><a href='#last'>FIRST</a><span style='display:inline-block;width:650px'>spacer</span>"
                "<a href='#last'>LAST</a></div><p id='last'>Target</p>";
        };
        for (const auto& css : {"overflow-x:auto", "overflow:auto hidden", "overflow:hidden;overflow-x:auto",
                 "overflow-x:auto!important;overflow:hidden", "--pan:auto;overflow-x:var(--pan)"}) {
            ReplayPlatform platform; platform.advance_per_byte = 10;
            const auto scene = layout(document(css), "overflow.xhtml", 360, 600, platform);
            assert(scene.horizontal_scroll_regions.size() == 1);
            const auto& region = scene.horizontal_scroll_regions.front();
            assert(region.parent == 0 && std::abs(region.viewport.width - 180) < .01f);
            assert(region.content_width > 700);
            const auto last = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) { return c.kind == CommandKind::Text && c.text == "LAST"; });
            assert(last != scene.commands.end());
            const SceneTextIndex text_index(scene);
            assert(!text_index.find_text("LAST").empty());
            assert(std::all_of(scene.links.begin(), scene.links.end(), [&](const auto& link) { return link.scroll_region == region.id; }));
            const auto text = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) { return c.kind == CommandKind::Text; });
            assert(text != scene.commands.end() && text->scroll_region == region.id);
            const auto clip = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) {
                return c.kind == CommandKind::Clip || c.kind == CommandKind::ClipPath;
            });
            assert(clip != scene.commands.end() && clip->scroll_region == 0);
            const auto cached = deserialize_scene(serialize_scene(scene));
            assert(cached.horizontal_scroll_regions.size() == 1 && cached.links.front().scroll_region == region.id);
        }
        for (const auto& css : {"overflow:visible", "overflow-x:hidden", "overflow:auto;overflow-x:hidden", "overflow-x:auto;overflow:visible",
                 "overflow-x:hidden!important;overflow:auto", "overflow:invalid", "overflow:auto hidden invalid"}) {
            ReplayPlatform platform; platform.advance_per_byte = 10;
            const auto scene = layout(document(css), "non-scroll.xhtml", 360, 600, platform);
            assert(scene.horizontal_scroll_regions.empty());
        }
        ReplayPlatform platform; platform.advance_per_byte = 10;
        const auto nested = layout("<style>body{margin:0}</style><div style='width:180px;height:100px;overflow-x:auto'>"
            "<div style='width:600px'><div style='width:300px;height:60px;white-space:nowrap;overflow:auto'>"
            "<span style='display:inline-block;width:900px'>nested</span><a href='#end'>END</a></div></div></div>",
            "nested.xhtml", 360, 600, platform);
        assert(nested.horizontal_scroll_regions.size() == 2);
        const auto& outer = nested.horizontal_scroll_regions[0];
        const auto& inner = nested.horizontal_scroll_regions[1];
        assert(outer.parent == 0 && inner.parent == outer.id);
        assert(outer.content_width >= 600 && inner.content_width >= 900);
        assert(nested.links.front().scroll_region == inner.id);
        // The spaces of a line that must not break count towards its width.
        const auto single = layout("<div style='width:200px;white-space:nowrap;overflow-x:auto'>one two three four "
            "five six seven eight nine ten eleven twelve</div>", "nowrap.xhtml", 360, 600, platform);
        assert(single.horizontal_scroll_regions.size() == 1);
        std::optional<float> top;
        for (const auto& c : single.commands) {
            if (c.kind != CommandKind::Text) continue;
            assert(!top || c.box.y == *top);
            top = c.box.y;
        }
    }
    {
        // Fixed pages cannot pan a table or an overflow box. A clipped
        // link or media control must not respond in the blank area beside it.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto fixed = layout_fixed(
            "<html><head><meta name='viewport' content='width=480,height=640'/><style>body{margin:0}.crop{position:absolute;left:10px;top:20px;"
            "width:40px;height:30px;overflow:hidden;padding:5px;border:2px solid}"
            ".inner{position:absolute;left:0;top:0;width:90px;height:26px;overflow:hidden}</style></head><body>"
            "<div class='crop'><div class='inner'><a href='#note'>InvisibleLink</a></div></div>"
            "<div class='crop' style='top:80px'><video controls='' src='movie.mp4' "
            "style='display:block;width:150px;height:40px'></video></div>"
            "<div class='crop' style='top:140px;overflow-x:auto;white-space:nowrap'>"
            "<a href='#start'>Initial</a><a href='#end'>Outside</a></div>"
            "<div style='width:130px;position:absolute;top:200px'>"
            "<table style='width:720px;table-layout:fixed'><tr><td style='width:240px'>"
            "<a href='#first'>First</a></td><td><a href='#last'>Last</a></td></tr></table></div></body></html>",
            "fixed.xhtml", 480, 640, platform, "en");
        const auto check = [](const Scene& scene) {
            assert(scene.horizontal_scroll_regions.empty());
            SceneInteractionIndex targets(scene);
            SceneTextIndex text(scene);
            assert(scene.links.size() == 4 && scene.media_regions.size() == 1);
            // Include padding, exclude the adjacent border.
            const auto note = targets.hit_test_link(61, 32), start = targets.hit_test_link(32, 155);
            const auto first = targets.hit_test_link(12, 212);
            const auto movie = targets.hit_test_media(61, 95);
            assert(note && note->href == "#note");
            assert(!targets.hit_test_link(62, 32) && !targets.hit_test_link(100, 32));
            assert(movie && movie->source == "movie.mp4");
            assert(!targets.hit_test_media(62, 95) && !targets.hit_test_media(45, 124));
            assert(start && start->href == "#start");
            assert(!targets.hit_test_link(100, 155) && !text.hit_test(100, 155, 0));
            assert(first && first->href == "#first");
            // Nothing clips the wide table: its second cell is on the page.
            assert(targets.hit_test_link(260, 212) && text.hit_test(260, 212, 0));
        };
        check(fixed);
        check(deserialize_scene(serialize_scene(fixed)));
    }
    {
        // Position:fixed marks the entire subtree, including clip/restore,
        // opacity groups and decoration. Siblings keep document space.
        ReplayPlatform platform; platform.advance_per_byte = 10;
        const auto fixed = layout("<style>body{margin:0}</style><div style='height:1800px;background:blue'>Prose</div>"
            "<div style='position:fixed;top:0;left:0;width:80px;height:40px;background:red;overflow:hidden;opacity:.7'>"
            "<span style='text-decoration:underline'>FIXED</span></div>", "fixed.xhtml", 360, 700, platform);
        bool has_fixed = false, has_text = false;
        for (const auto& command : fixed.commands) {
            if (command.kind == CommandKind::Text && command.text == "FIXED") { assert(command.viewport_fixed); has_fixed = true; }
            if (command.kind == CommandKind::Text && command.text == "Prose") { assert(!command.viewport_fixed); has_text = true; }
        }
        assert(has_fixed && has_text);
        assert(std::any_of(fixed.commands.begin(), fixed.commands.end(), [](const auto& c) { return c.kind == CommandKind::OpacityBegin && c.viewport_fixed; }));
        const auto restored = deserialize_scene(serialize_scene(fixed));
        assert(std::count_if(fixed.commands.begin(), fixed.commands.end(), [](const auto& c) { return c.viewport_fixed; }) ==
            std::count_if(restored.commands.begin(), restored.commands.end(), [](const auto& c) { return c.viewport_fixed; }));
    }
    {
        // A 150x75 top semicircle needs 75px corner radii, not 37.5px.
        // Adjacent radii share an edge budget; an individual corner may use
        // the full edge when the other corner on that edge is square.
        ReplayPlatform platform;
        const auto scene = layout("<style>body{margin:0}div{width:150px;height:75px;"
            "background:#f75555;border-radius:75px 75px 0 0}</style><div></div>",
            "semicircle.xhtml", 390, 700, platform);
        const auto fill = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) {
            return c.kind == CommandKind::ClipPath;
        });
        // The colour is painted through the box's outline.
        const auto painted = [](const Scene& s) {
            for (std::size_t i = 1; i < s.commands.size(); ++i)
                if (s.commands[i - 1].kind == CommandKind::ClipPath && s.commands[i].kind == CommandKind::Fill &&
                    s.commands[i].color == 0xfff75555) return true;
            return false;
        };
        assert(fill != scene.commands.end() && painted(scene));
        assert(fill->path.size() > 6);
        assert(std::abs(fill->path[1] - (fill->box.x + 75)) < .01f);
        assert(std::abs(fill->path[4] - (fill->box.x + 75)) < .01f);
        const auto bytes = serialize_scene(scene);
        const auto restored = deserialize_scene(bytes);
        const auto copy = std::find_if(restored.commands.begin(), restored.commands.end(), [](const auto& c) {
            return c.kind == CommandKind::ClipPath;
        });
        assert(copy != restored.commands.end() && copy->path == fill->path);
        for (const auto& sample : std::vector<std::pair<std::string, float>>{
            {"75px", 37.5f}, {"0 75px 0 0 / 200px 75px 0 0", 0.f}}) {
            const auto edge = layout("<style>body{margin:0}div{width:150px;height:75px;"
                "background:#f75555;border-radius:" + sample.first + "}</style><div></div>",
                "corner-edge-budgets.xhtml", 390, 700, platform);
            const auto ink = std::find_if(edge.commands.begin(), edge.commands.end(), [](const auto& c) {
                return c.kind == CommandKind::ClipPath;
            });
            assert(ink != edge.commands.end() && painted(edge) && ink->path.size() > 6);
            assert(std::abs(ink->path[1] - (ink->box.x + sample.second)) < .01f);
            if (sample.second == 0) assert(std::abs(ink->path[4] - (ink->box.x + 75)) < .01f);
        }
    }

    {
        // Presentational hints must retain A/a and I/i case and yield to CSS.
        ReplayPlatform platform;
        platform.advance_per_byte = 8;
        const auto marker_scene = [&](const std::string& markup, int width = 390) {
            return layout("<style>body{margin:0}li{margin:0}</style>" + markup,
                          "legacy-list-types.xhtml", width, 700, platform);
        };
        const auto count = [](const Scene& scene, const char* mark) {
            return std::count_if(scene.commands.begin(), scene.commands.end(), [&](const auto& c) {
                if (std::string_view(mark) == "square") return c.kind == CommandKind::Fill;
                return c.kind == CommandKind::Ellipse && c.font == (std::string_view(mark) == "circle");
            });
        };
        const char* disc = "disc"; const char* circle = "circle"; const char* square = "square";
        for (const int width : {320, 768}) {
            const auto scene = marker_scene("<ul type='disc'><li>Disc</li></ul>"
                "<ul type='CiRcLe'><li>Circle</li></ul><ul type='square'><li>Square</li></ul>", width);
            for (const auto* mark : {disc, circle, square}) {
                assert(count(scene, mark) == 1);
                assert(count(deserialize_scene(serialize_scene(scene)), mark) == 1);
            }
        }
        const auto css = marker_scene("<style>ul{list-style-type:square}</style>"
            "<ul type='circle'><li>Author CSS wins</li></ul>");
        assert(count(css, circle) == 0 && count(css, square) == 1);
        const auto inline_css = marker_scene("<ul type='square' style='list-style-type:circle'><li>Inline CSS wins</li></ul>");
        assert(count(inline_css, circle) == 1);
        const auto items = marker_scene("<ul type='square'><li type='circle'>Item hint</li>"
            "<li type='invalid'>Inherited square</li></ul>");
        assert(count(items, circle) == 1 && count(items, square) == 1);
        for (const auto& pair : std::vector<std::pair<std::string, std::string>>{
                {"1", "1."}, {"a", "a."}, {"A", "A."}, {"i", "i."}, {"I", "I."}}) {
            const auto scene = marker_scene("<ol type='" + pair.first + "'><li>Entry</li></ol>");
            assert(std::any_of(scene.commands.begin(), scene.commands.end(), [&](const auto& c) {
                return c.kind == CommandKind::Text && c.text == pair.second;
            }));
        }
    }

    {
        ReplayPlatform platform;
        platform.advance_per_byte = 8;
        const std::string source = "<style>body{margin:0}img{width:20px;height:20px}</style>"
            "<a class='duokan-footnote'><img src='note.png' alt='多看注释 &amp; exact text'/></a>"
            "<span id='bookcore-inline-note-1'>author target</span>"
            "<a class='duokan-footnote'><img src='note.png' alt='  '/></a>"
            "<img src='ordinary.png' alt='ordinary image must not become a note'/>"
            "<a class='duokan-footnote' href='#author'><img src='note.png' alt='author link wins'/></a>"
            "<p id='author'>Original note</p>";
        const auto scene = layout(source, "inline-notes.xhtml", 390, 700, platform);
        SceneInteractionIndex index(scene);
        const auto note = index.element_anchor("bookcore-inline-note-2");
        assert(note && note->footnote && note->footnote_text == "多看注释 & exact text");
        const auto hit = index.hit_test_link(note->bounds.x + 1, note->bounds.y + 1);
        assert(hit && hit->footnote && hit->href == "#bookcore-inline-note-2");
        assert(std::none_of(scene.links.begin(), scene.links.end(), [](const auto& link) {
            return link.href == "#bookcore-inline-note-3";
        }));
        const auto restored = deserialize_scene(serialize_scene(scene));
        SceneInteractionIndex restored_index(restored);
        assert(restored_index.element_anchor("bookcore-inline-note-2")->footnote_text == note->footnote_text);
        const auto wide = layout(source, "inline-notes.xhtml", 768, 700, platform);
        SceneInteractionIndex wide_index(wide);
        assert(wide_index.element_anchor("bookcore-inline-note-2")->footnote_text == note->footnote_text);
        assert(std::any_of(scene.links.begin(), scene.links.end(), [](const auto& link) { return link.href == "#author"; }));
    }

    {
        ReplayPlatform platform;
        platform.advance_per_byte = 8;
        const auto scene = layout(
            "<style>*{margin:0;padding:0}table{width:720px;table-layout:fixed}"
            "td{width:240px;height:36px}</style><table><tr>"
            "<td>alpha</td><td>beta</td><td>gamma</td></tr></table>",
            "wide-table.xhtml", 320, 180, platform);
        assert(scene.horizontal_scroll_regions.size() == 1);
        const auto& region = scene.horizontal_scroll_regions.front();
        assert(region.id == 1 && region.parent == 0);
        assert(std::abs(region.viewport.width - 320.f) < .01f);
        assert(region.content_width >= 719.f);
        assert(std::any_of(scene.commands.begin(), scene.commands.end(),
            [](const Command& command) { return command.scroll_region == 1; }));
        const auto restored = deserialize_scene(serialize_scene(scene));
        assert(restored.horizontal_scroll_regions == scene.horizontal_scroll_regions);
        assert(project_scene_window(restored, 0, 180).horizontal_scroll_regions ==
            scene.horizontal_scroll_regions);

        auto invalid = scene;
        invalid.commands.front().scroll_region = 2;
        assert(rejects([&] { (void)serialize_scene(invalid); }));
        invalid = scene;
        invalid.horizontal_scroll_regions.front().content_width = 319;
        assert(rejects([&] { (void)serialize_scene(invalid); }));
    }

    {
        // Float-free width must not become the percentage containing block.
        ReplayPlatform platform;
        struct Case { const char* side; const char* block; float x, y, width; };
        for(const auto& item : std::vector<Case>{
            {"left", "width:100px;margin:0 auto", 110, 0, 100},
            {"right", "width:100px;margin:0 auto", 30, 0, 100},
            {"left", "width:50%;margin:0 auto", 100, 0, 120},
            {"right", "width:50%;margin:0 auto", 20, 0, 120},
            {"left", "padding:0 5%;border:2px solid black", 80, 0, 160},
            {"right", "padding:0 5%;border:2px solid black", 0, 0, 160},
            {"left", "width:40%;padding:0 5%;border:2px solid black", 80, 0, 124},
            {"left", "clear:both;width:100px;margin:0 auto", 70, 96, 100},
        }) {
            const auto scene = layout("<style>*{margin:0;padding:0}"
                "#panel{width:240px}#float{width:80px;height:96px;float:" + std::string(item.side) +
                "}#block{overflow:hidden;height:24px;" + item.block + "}</style>"
                "<section id='panel'><div id='float'></div><div id='block'>Text</div></section>",
                "float-block.xhtml", 360, 200, platform);
            const auto check = [&](const Scene& value) {
                const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                    [](const auto& anchor) { return anchor.id == "block"; });
                assert(found != value.anchors.end());
                assert(std::abs(found->bounds.x - item.x) < .01f);
                assert(std::abs(found->bounds.y - item.y) < .01f);
                assert(std::abs(found->bounds.width - item.width) < .01f);
                // The anchor is the border box.
                assert(std::abs(found->bounds.height - (item.x == 80 || !item.x ? 28.f : 24.f)) < .01f);
            };
            check(scene);
            check(deserialize_scene(serialize_scene(scene)));
            check(project_scene_window(scene, 0, 200));
        }
        for(const auto& item : std::vector<Case>{
            {"left", "min-width:160px", 80, 48, 160},
            {"left", "min-width:200px", 0, 96, 240},
            {"left", "max-width:100px", 90, 0, 100},
        }) {
            const auto scene = layout("<style>*{margin:0;padding:0}"
                "#panel{width:240px}#float{width:80px;height:96px;float:left}"
                "#right{width:40px;height:48px;float:right}"
                "#block{overflow:hidden;height:24px;margin:0 auto;" + std::string(item.block) + "}</style>"
                "<section id='panel'><div id='float'></div><div id='right'></div>"
                "<div id='block'>Text</div></section>", "float-limits.xhtml", 360, 200, platform);
            for(const auto& value : {scene, deserialize_scene(serialize_scene(scene)), project_scene_window(scene, 0, 200)}) {
                const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                    [](const auto& anchor) { return anchor.id == "block"; });
                assert(found != value.anchors.end());
                assert(std::abs(found->bounds.x - item.x) < .01f);
                assert(std::abs(found->bounds.y - item.y) < .01f);
                assert(std::abs(found->bounds.width - item.width) < .01f);
            }
        }
    }

    {
        // Fixed geometry belongs to the portable engine, not Android Canvas.
        // Later long content and CSS widths must not feed intrinsic columns.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        struct Case { const char* columns; float grid, first, second; };
        for(const auto& item : std::vector<Case>{
            {"", 240, 120, 120},
            {"<colgroup><col style='width:100px'><col style='width:50px'></colgroup>", 240, 160, 80},
            {"<colgroup><col style='width:160px'><col style='width:160px'></colgroup>", 320, 160, 160},
            {"<colgroup><col style='width:80%'><col style='width:80%'></colgroup>", 240, 120, 120},
            {"<colgroup><col style='width:60px'><col style='width:80%'></colgroup>", 240, 60, 180},
        }) {
            const auto scene = layout("<style>*{margin:0;padding:0}body{font:16px/24px serif}"
                "table{table-layout:fixed;width:240px;border-spacing:0}</style>"
                "<table id='grid'>" + std::string(item.columns) +
                "<tr><td id='a'>A</td><td id='b'>B</td></tr>"
                "<tr><td style='width:500px'>UnbreakableLaterContent</td><td>Other</td></tr></table>",
                "fixed-table.xhtml", 360, 200, platform);
            const auto check = [&](const Scene& value) {
                for(const auto& entry : std::vector<std::pair<const char*, float>>{
                    {"grid", item.grid}, {"a", item.first}, {"b", item.second}}) {
                    const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                        [&](const auto& anchor) { return anchor.id == entry.first; });
                    assert(found != value.anchors.end());
                    assert(std::abs(found->bounds.width - entry.second) < .01f);
                }
            };
            check(scene);
            check(deserialize_scene(serialize_scene(scene)));
            check(project_scene_window(scene, 0, 200));
        }
        const auto spanning = layout("<style>*{margin:0;padding:0}"
            "table{table-layout:fixed;width:240px;border-spacing:0}</style>"
            "<table><colgroup><col style='width:60px'><col><col></colgroup>"
            "<tr><td id='span' colspan='2' style='width:140px'>Title</td><td id='tail'>Tail</td></tr>"
            "<tr><td>A</td><td>B</td><td>C</td></tr></table>", "fixed-span.xhtml", 360, 200, platform);
        for(const auto& entry : std::vector<std::pair<const char*, float>>{{"span", 130}, {"tail", 110}}) {
            const auto found = std::find_if(spanning.anchors.begin(), spanning.anchors.end(),
                [&](const auto& anchor) { return anchor.id == entry.first; });
            assert(found != spanning.anchors.end());
            assert(std::abs(found->bounds.width - entry.second) < .01f);
        }
        const auto caption = layout("<style>*{margin:0;padding:0}"
            "table{table-layout:fixed;width:240px;border-spacing:0}</style>"
            "<table id='grid'><caption>ABCDEFGHIJKLMNOPQRSTUVWXYZ1234</caption>"
            "<tr><td id='a'>A</td><td>B</td></tr></table>", "fixed-caption.xhtml", 360, 200, platform);
        const auto grid = std::find_if(caption.anchors.begin(), caption.anchors.end(),
            [](const auto& anchor) { return anchor.id == "grid"; });
        assert(grid != caption.anchors.end());
        assert(std::abs(grid->bounds.width - 300.f) < .01f);
        const auto group = layout("<style>*{margin:0;padding:0}"
            "table{table-layout:fixed;width:240px;border-spacing:0}</style>"
            "<table><colgroup style='width:60px'><col><col></colgroup>"
            "<tr><td id='a' style='width:100px'>A</td><td id='b'>B</td></tr></table>",
            "fixed-colgroup.xhtml", 360, 200, platform);
        for(const auto& entry : std::vector<std::pair<const char*, float>>{{"a", 100}, {"b", 140}}) {
            const auto found = std::find_if(group.anchors.begin(), group.anchors.end(),
                [&](const auto& anchor) { return anchor.id == entry.first; });
            assert(found != group.anchors.end());
            assert(std::abs(found->bounds.width - entry.second) < .01f);
        }
    }

    {
        // A small source with huge spans must not expand into unbounded dense
        // cell and collapsed-border matrices. This is a core invariant, not
        // an Android-only guard.
        ReplayPlatform platform;
        platform.advance_per_byte = 8;
        std::string rows;
        for(int row = 0; row < 129; ++row) {
            rows += "<tr><td id='r" + std::to_string(row) +
                "' colspan='1000'>Row " + std::to_string(row) + "</td></tr>";
        }
        const auto spanned = layout("<style>*{margin:0;padding:0}body{font:16px/20px serif}"
            "table{border-spacing:0;border-collapse:collapse}</style><table>" + rows + "</table>",
            "table-budget-span.xhtml", 360, 600, platform);
        // A span ends at the last column; a row with too many cells is given
        // up as a grid, never its text.
        const auto shown_plainly = [](const Scene& scene) {
            return std::any_of(scene.warnings.begin(), scene.warnings.end(), [](const auto& value) {
                return value.find("shown as plain content") != std::string::npos;
            });
        };
        const auto painted = [](const Scene& scene, std::string_view text) {
            return std::count_if(scene.commands.begin(), scene.commands.end(),
                [&](const auto& c) { return c.kind == CommandKind::Text && c.text == text; });
        };
        assert(!shown_plainly(spanned) && spanned.warnings.size() == 1 && painted(spanned, "Row") == 129 && painted(spanned, "128") == 1);
        const auto replay = deserialize_scene(serialize_scene(spanned));
        assert(replay.warnings == spanned.warnings);

        std::string columns = "<style>*{margin:0;padding:0}body{font:16px/20px serif}"
            "table{border-spacing:0}</style><table><tr>";
        for(int column = 0; column < 270; ++column) columns +=
            "<td id='c" + std::to_string(column) + "'>C</td>";
        columns += "</tr></table>";
        const auto wide = layout(columns, "table-budget-columns.xhtml", 360, 600, platform);
        assert(shown_plainly(wide) || !wide.horizontal_scroll_regions.empty());
        std::size_t letters = 0;
        for (const auto& c : wide.commands) if (c.kind == CommandKind::Text) letters += c.text.size();
        assert(letters == 270);

        std::string aggregate = "<style>*{margin:0;padding:0}body{font:16px/20px serif}"
            "table{border-spacing:0;border-collapse:collapse}</style>";
        for(int table = 0; table < 2; ++table) {
            aggregate += "<table>";
            for(int row = 0; row < 128; ++row) aggregate +=
                "<tr><td id='d" + std::to_string(table) + "_" + std::to_string(row) +
                "' colspan='256'>Cell</td></tr>";
            aggregate += "</table>";
        }
        aggregate += "<table><tr><td id='document-overflow'>Overflow</td></tr></table>";
        const auto bounded_document = layout(
            aggregate, "table-budget-document.xhtml", 360, 600, platform);
        assert(painted(bounded_document, "Cell") == 256 && painted(bounded_document, "Overflow") == 1);
    }

    {
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        int wrapped = 0;
        for(float width = 120; width <= 330; width += 15) {
            const auto scene = layout("<html lang='zh'><style>*{margin:0;padding:0}"
                "body{font:16px/24px serif;text-align:justify}</style><body>"
                "为头的小喽啰叫道：“你众人都来救大王。”</body></html>",
                "soft-line-opening.xhtml", width, 240, platform);
            const auto mark = std::find_if(scene.commands.begin(), scene.commands.end(),
                [](const Command& command) { return command.kind == CommandKind::Text &&
                    command.text == "“" && command.box.x < .01f && command.box.width < 15.01f; });
            if(mark == scene.commands.end()) continue;
            ++wrapped;
            assert(mark->box.y > scene.commands.front().box.y);
            const auto check = [](const Scene& value) {
                const auto quote = std::find_if(value.commands.begin(), value.commands.end(),
                    [](const Command& command) { return command.kind == CommandKind::Text && command.text == "“"; });
                assert(quote != value.commands.end());
                assert(std::abs(quote->text_offset_x + 15.f) < .01f);
            };
            check(scene);
            check(deserialize_scene(serialize_scene(scene)));
            check(project_scene_window(scene, mark->box.y, mark->box.y + 48));
        }
        assert(wrapped > 0);
    }

    {
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        struct Case { const char* parent; const char* header; float left; };
        for(const auto& item : std::vector<Case>{
            {"", "", 80}, {"text-align:left", "", 0},
            {"text-align:right", "", 160}, {"text-align:start", "", 80},
            {"text-align:end", "", 160}, {"direction:rtl", "", 80},
            {"direction:rtl;text-align:end", "", 0},
            {"", "text-align:inherit", 0}, {"", "text-align:unset", 0},
            {"text-align:right", "text-align:initial", 0},
            {"", "text-align:left", 0}, {"", "text-align:right", 160},
        }) {
            const auto scene = layout("<style>*{margin:0;padding:0}body{font:16px/24px serif}"
                "table{border-spacing:0}</style><table style='width:200px;" + std::string(item.parent) +
                "'><tr><th id='header' style='" + item.header + "'><span id='label'>Head</span></th>"
                "</tr></table>", "header-default.xhtml", 320, 200, platform);
            const auto check = [&](const Scene& value) {
                const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                    [](const auto& anchor) { return anchor.id == "label"; });
                assert(found != value.anchors.end());
                if(std::abs(found->bounds.x - item.left) >= .01f)
                    std::cerr << "header default: parent=" << item.parent << " header=" << item.header
                        << " expected=" << item.left << " actual=" << found->bounds.x << '\n';
                assert(std::abs(found->bounds.x - item.left) < .01f);
                assert(std::abs(found->bounds.width - 40.f) < .01f);
            };
            check(scene);
            check(deserialize_scene(serialize_scene(scene)));
            check(project_scene_window(scene, 0, 100));
        }
    }

    {
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto scene = layout("<style>*{margin:0;padding:0}body{font:16px/24px serif}"
            "table{border-spacing:0}#relative{position:relative;left:7px;top:11px}</style>"
            "<table style='width:200px'><caption id='title'><span id='label'>Title</span></caption>"
            "<tr><td>Wide</td></tr></table><p><span id='relative'><span id='nested'>Offset</span></span></p>",
            "caption-default.xhtml", 320, 200, platform);
        const auto check = [](const Scene& value) {
            const auto anchor = [&](const char* id) -> const Box& {
                const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                    [&](const auto& item) { return item.id == id; });
                assert(found != value.anchors.end());
                return found->bounds;
            };
            const auto& title = anchor("title");
            const auto& label = anchor("label");
            assert(std::abs(label.width - 50.f) < .01f);
            assert(std::abs(label.x + label.width / 2 - title.x - title.width / 2) < .01f);
            const auto text = std::find_if(value.commands.begin(), value.commands.end(),
                [](const Command& command) { return command.kind == CommandKind::Text && command.text == "Offset"; });
            assert(text != value.commands.end());
            for(const auto* id : {"relative", "nested"}) {
                const auto& actual = anchor(id);
                assert(std::abs(actual.x - text->box.x) < .01f);
                assert(std::abs(actual.y - text->box.y) < .01f);
                assert(std::abs(actual.width - text->box.width) < .01f);
            }
        };
        check(scene);
        check(deserialize_scene(serialize_scene(scene)));
        check(project_scene_window(scene, 0, 100));
    }

    {
        // Opposite cell padding exposes the missing baseline minimum even
        // with the portable platform's deliberately constant font metrics.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto scene = layout("<style>*{margin:0;padding:0}body{font:16px/24px serif}"
            "table{border-spacing:0}td{vertical-align:baseline}.marker{display:inline-block;width:0;height:0}"
            "</style><table id='grid'><tr><td style='padding:1px 0 15px'>A<span class='marker' id='a'></span>"
            "</td><td style='padding:15px 0 1px'>B<span class='marker' id='b'></span></td></tr></table>",
            "baseline.xhtml", 320, 200, platform);
        const auto check = [](const Scene& value) {
            const auto anchor = [&](const char* id) -> const Box& {
                const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                    [&](const auto& item) { return item.id == id; });
                assert(found != value.anchors.end());
                return found->bounds;
            };
            assert(std::abs(anchor("a").y - anchor("b").y) < .01f);
            assert(std::abs(anchor("grid").height - 54.f) < .01f);
        };
        check(scene);
        check(deserialize_scene(serialize_scene(scene)));
        check(project_scene_window(scene, 0, 100));
    }

    {
        // A wave is a smooth portable curve, not a quarter-period zigzag.
        // Every shadow must translate all cubic controls, not just endpoints.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto scene = layout("<style>body{margin:0;font:24px/40px serif;"
            "text-decoration:underline wavy blue 2px;text-decoration-skip-ink:none;"
            "text-shadow:7px 11px red}</style><body>HHHH</body>",
            "wave.xhtml", 320, 200, platform);
        const auto foreground = std::find_if(scene.commands.begin(), scene.commands.end(), [](const Command& c) {
            return c.kind == CommandKind::TextDecoration;
        });
        const auto shadow = std::find_if(scene.commands.begin(), scene.commands.end(), [](const Command& c) {
            return c.kind == CommandKind::TextDecorationShadow;
        });
        assert(foreground != scene.commands.end() && shadow != scene.commands.end());
        const auto& path = foreground->path;
        assert(path.size() > 10 && path[0] == 0 && path[3] == 2);
        assert(path.size() == shadow->path.size());
        assert((path.size() - 3) % 7 == 0);
        float x = path[1], y = path[2];
        float previous_dx = 0, previous_dy = 0;
        for (std::size_t i = 3; i < path.size(); i += 7) {
            assert(path[i] == 2);
            const float dx = path[i+1]-x, dy = path[i+2]-y;
            assert(dx > 0);
            if (i > 3) {
                // C1 tangent direction survives a shortened final segment.
                assert(std::abs(dy/dx - previous_dy/previous_dx) < .001f);
            }
            previous_dx = path[i+5]-path[i+3];
            previous_dy = path[i+6]-path[i+4];
            x = path[i+5]; y = path[i+6];
        }
        for (std::size_t i = 0; i < path.size();) {
            assert(path[i] == shadow->path[i]);
            const auto points = path[i++] == 0 ? 1 : 3;
            for (int point = 0; point < points; ++point, i += 2) {
                assert(std::abs(shadow->path[i]-path[i]-7) < .001f);
                assert(std::abs(shadow->path[i+1]-path[i+1]-11) < .001f);
            }
        }
        const auto copy = deserialize_scene(serialize_scene(scene));
        const auto copied = std::find_if(copy.commands.begin(), copy.commands.end(), [](const Command& c) {
            return c.kind == CommandKind::TextDecoration;
        });
        assert(copied != copy.commands.end() && copied->path == path);
    }

    {
        // Skip-ink cuts the shared curve; restarting its phase at a gap would
        // change the wave and its shadow even though the glyphs did not move.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        platform.decoration_ink = {{9.3f, 12.2f, 0}};
        const auto scene = layout("<style>body{margin:0;font:24px/40px serif;"
            "text-decoration:underline wavy blue 2px;text-decoration-skip-ink:all;"
            "text-shadow:7px 11px red}</style><body>HHHH</body>",
            "wave-gap.xhtml", 320, 200, platform);
        const auto line = std::find_if(scene.commands.begin(), scene.commands.end(), [](const Command& c) {
            return c.kind == CommandKind::TextDecoration;
        });
        assert(line != scene.commands.end());
        const auto& path = line->path;
        const float origin = path[1], center = path[2];
        int starts = 0;
        for (std::size_t i = 0; i < path.size();) {
            const float verb = path[i++];
            if (verb == 0) {
                ++starts;
                const double phase = (path[i]-origin) / 6.0 * 6.2831853071795864769;
                assert(std::abs(path[i+1]-center-1.5*std::sin(phase)) < .001);
                i += 2;
            } else {
                assert(verb == 2);
                i += 6;
            }
        }
        assert(starts == 2 && platform.decoration_ink_calls == 1);
    }

    {
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto scene = layout("<style>body{margin:0;font:24px/40px serif;"
            "text-decoration:underline wavy blue 2px;text-decoration-skip-ink:none}"
            "</style><body>" + std::string(20000, 'H') + "</body>",
            "wave-budget.xhtml", 240000, 200, platform);
        const auto line = std::find_if(scene.commands.begin(), scene.commands.end(), [](const Command& c) {
            return c.kind == CommandKind::TextDecoration;
        });
        assert(line != scene.commands.end());
        assert(line->path.size() <= 3 + 4096 * 7);
        assert(std::count(scene.warnings.begin(), scene.warnings.end(),
            "Text decoration wave segment budget exceeded") == 1);
        std::size_t painted = 0;
        for (const auto& c : scene.commands) if (c.kind == CommandKind::Text) painted += c.text.size();
        assert(painted == 20000);
    }

    {
        // A 64-layer author effect must not run the same outline intersection
        // query 65 times (shadow layers plus foreground) per stroke band.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        std::string effects;
        for (int i = 0; i < 64; ++i) {
            if (i) effects += ',';
            effects += "1px 2px red";
        }
        const auto scene = layout("<style>body{margin:0;font:20px/30px serif;"
            "text-decoration:underline solid blue 2px;text-shadow:" + effects +
            "}</style><body>HH</body>", "layers.xhtml", 320, 200, platform);
        assert(platform.decoration_ink_calls == 1);
        assert(std::count_if(scene.commands.begin(), scene.commands.end(), [](const Command& c) {
            return c.kind == CommandKind::TextDecorationShadow;
        }) == 64);
    }

    {
        // Origin geometry is shared-core behavior, not Android font flags.
        // Ancestor currentColor survives blue/raised descendants; their own
        // decoration adds a third line rather than replacing either ancestor.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto scene = layout("<style>body{margin:0;font:24px/60px serif;color:red}"
            ".origin{text-decoration:underline overline;text-decoration-thickness:2px;"
            "text-decoration-skip-ink:none}sup{font-size:12px;vertical-align:super;color:blue;"
            "text-decoration:underline solid blue 1px}</style>"
            "<body><span class='origin'>a<sup>x</sup>b</span></body>",
            "origins.xhtml", 320, 200, platform);
        std::size_t red = 0, blue = 0;
        for (const auto& command : scene.commands) if (command.kind == CommandKind::TextDecoration) {
            assert(command.decoration_origin != 0);
            if (command.color == 0xffff0000U) { ++red; assert(command.box.width == 30); }
            else { ++blue; assert(command.color == 0xff0000ffU && command.stroke_width == 1); }
        }
        assert(red == 2 && blue == 1);
        const auto cache = serialize_scene(scene);
        const auto restored = deserialize_scene(cache);
        assert(restored.commands.size() == scene.commands.size());
        for (std::size_t i = 0; i < scene.commands.size(); ++i) {
            assert(restored.commands[i].path == scene.commands[i].path);
            assert(restored.commands[i].color == scene.commands[i].color);
            assert(restored.commands[i].decoration_origin == 0); // never persist pointer identities
        }
    }

    {
        // Non-text edge space has portable paint paths, not phantom glyphs or
        // anchors. Intrinsic layout and replay preserve each interval once.
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto scene = layout("<style>*{margin:0;padding:0}body{font:24px/60px serif;color:red}"
            ".origin{text-decoration:underline solid red 2px;text-decoration-skip-ink:none}"
            ".edge{margin:0 5px;padding:0 7px;border:2px solid #888;"
            "text-shadow:4px 6px blue}</style>"
            "<body><table><tr><td><span class='origin'>a<span class='edge'></span>b</span></td></tr></table></body>",
            "edge-space.xhtml", 320, 200, platform);
        const auto a = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) {
            return c.kind == CommandKind::Text && c.text == "a";
        });
        const auto b = std::find_if(scene.commands.begin(), scene.commands.end(), [](const auto& c) {
            return c.kind == CommandKind::Text && c.text == "b";
        });
        assert(a != scene.commands.end() && b != scene.commands.end());
        assert(std::abs(b->box.x - a->box.x - a->box.width - 28) < .01f);
        float red_width = 0, shadow_width = 0;
        for (const auto& command : scene.commands) {
            if (command.kind == CommandKind::TextDecoration) red_width += command.box.width;
            if (command.kind == CommandKind::TextDecorationShadow) {
                shadow_width += command.box.width;
                assert(command.text_node == 0 && !command.shaped_text);
                assert(command.color == 0xff0000ff);
            }
            assert(command.kind != CommandKind::TextShadow);
        }
        assert(std::abs(red_width - 48) < .01f);
        assert(shadow_width >= 28);
        const auto restored = deserialize_scene(serialize_scene(scene));
        assert(restored.commands.size() == scene.commands.size());
        for (std::size_t i = 0; i < scene.commands.size(); ++i) {
            assert(restored.commands[i].path == scene.commands[i].path);
            assert(restored.commands[i].box.x == scene.commands[i].box.x);
            assert(restored.commands[i].box.width == scene.commands[i].box.width);
        }
    }

    {
        // EPUB tables use normal CSS font inheritance, not the legacy HTML
        // quirks-mode reset. Check the portable font descriptions before and
        // after serialization, independently of an Android typeface adapter.
        ReplayPlatform platform;
        platform.advance_per_byte = 8;
        const auto scene = layout("<!DOCTYPE html><html><style>"
            "body{font:italic 700 24px/42px serif}div{font-size:32px}"
            "table{border-spacing:0}</style><body><div>"
            "<p style='color:red'>MMM</p><table><caption style='color:green'>MMM</caption>"
            "<tr><td style='color:blue'>MMM</td><td><table><tr>"
            "<td style='color:cyan'>MMM</td></tr></table></td></tr></table></div>"
            "<table style='font:normal 400 16px/24px serif'><tr>"
            "<td style='color:black'>MMM</td><th style='color:magenta'>MMM</th>"
            "</tr></table></body></html>", "table-font.xhtml", 360, 480, platform);
        auto check = [](const Scene& value) {
            struct Expected { std::uint32_t color; float size; int weight; bool italic; };
            for (const auto& expected : {Expected{0xffff0000, 32, 700, true},
                Expected{0xff008000, 32, 700, true}, Expected{0xff0000ff, 32, 700, true},
                Expected{0xff00ffff, 32, 700, true}, Expected{0xff000000, 16, 400, false},
                Expected{0xffff00ff, 16, 700, false}}) {
                const auto text = std::find_if(value.commands.begin(), value.commands.end(),
                    [&](const Command& command) { return command.kind == CommandKind::Text &&
                        command.text == "MMM" && command.color == expected.color; });
                assert(text != value.commands.end());
                const auto font = std::find_if(value.fonts.begin(), value.fonts.end(),
                    [&](const FontDefinition& font) { return font.id == text->font; });
                assert(font != value.fonts.end());
                assert(font->size == expected.size && font->weight == expected.weight &&
                    font->italic == expected.italic);
            }
        };
        check(scene);
        check(deserialize_scene(serialize_scene(scene)));
    }

    {
        // Caption min-content constrains the grid, including nested tables.
        // The deterministic platform proves this is shared layout geometry,
        // not an Android text-size/background-rounding correction.
        const auto check = [](const Scene& value, float grid_width, float caption_width,
                              float caption_left) {
            const auto anchor = [&](const char* id) -> const Box& {
                const auto found = std::find_if(value.anchors.begin(), value.anchors.end(),
                    [&](const ElementAnchor& a) { return a.id == id; });
                assert(found != value.anchors.end());
                return found->bounds;
            };
            const auto& caption = anchor("title");
            assert(std::abs(anchor("grid").width - grid_width) < .001f);
            assert(std::abs(caption.width - caption_width) < .001f);
            assert(std::abs(caption.x - caption_left) < .001f);
            for (const auto& command : value.commands) {
                if (command.kind == CommandKind::Text && command.color == 0xff0000ff &&
                    command.text.find_first_not_of(" \n\t") != std::string::npos) {
                    assert(command.box.x >= caption.x - .001f);
                    assert(command.box.x + command.box.width <= caption.x + caption.width + .001f);
                }
            }
        };
        for (const auto* side : {"top", "bottom"}) {
            for (const auto* width : {"auto", "20px", "10%", "220px"}) {
                ReplayPlatform platform;
                platform.advance_per_byte = 10;
                const auto scene = layout(std::string("<style>*{margin:0;padding:0}") +
                    "body{font:16px/24px serif}table{border-spacing:0;width:" + width +
                    "}caption{text-align:left;color:blue;caption-side:" + side +
                    "}</style><table id='grid'><caption id='title'>BookCoreCaption</caption>"
                    "<tr><td>A</td><td>B</td></tr></table>", "caption.xhtml", 360, 480, platform);
                const float expected = std::string_view(width) == "220px" ? 220.f : 150.f;
                check(scene, expected, expected, 0);
                check(deserialize_scene(serialize_scene(scene)), expected, expected, 0);
            }
        }
        for (const bool nested : {false, true}) {
            ReplayPlatform platform;
            platform.advance_per_byte = 10;
            const auto scene = layout(std::string("<style>*{margin:0;padding:0}") +
                "body{font:16px/24px serif}table{border-spacing:0}caption{text-align:left;color:blue}</style>" +
                (nested ? "<table><tr><td>" : "") +
                "<table id='grid'><caption id='title'>Alpha Beta Gamma</caption><tr><td>A</td><td>B</td>"
                "</tr></table>" + (nested ? "</td><td>Z</td></tr></table>" : ""),
                "caption-wrap.xhtml", 360, 480, platform);
            check(scene, 50, 50, 0);
            check(deserialize_scene(serialize_scene(scene)), 50, 50, 0);
        }
        ReplayPlatform platform;
        platform.advance_per_byte = 10;
        const auto framed = layout("<style>*{margin:0;padding:0}body{font:16px/24px serif}"
            "table{border-spacing:0;border:5px solid black;padding:7px}"
            "caption{text-align:left;color:blue;border:2px solid green;padding:6px;margin:3px}</style>"
            "<table id='grid'><caption id='title'>BookCoreCaption</caption><tr><td>A</td><td>B</td>"
            "</tr></table>", "caption-box.xhtml", 360, 480, platform);
        // An id names the border box, of a caption as of the grid.
        check(framed, 172, 166, 3);
        check(deserialize_scene(serialize_scene(framed)), 172, 166, 3);

        for (const auto* side : {"top", "bottom"}) {
            for (const auto* model : {"separate", "collapse"}) {
                ReplayPlatform effect_platform;
                effect_platform.advance_per_byte = 10;
                const auto decorated = layout(std::string("<style>*{margin:0;padding:0}") +
                    "body{font:16px/24px serif}table{border-spacing:0;border-collapse:" + model +
                    ";border:2px solid black;padding:6px;background:red;outline:1px solid magenta;"
                    "box-shadow:3px 4px orange}caption{text-align:left;color:blue;margin:12px;caption-side:" +
                    side + "}</style><table><caption id='title'>BookCoreCaption</caption>"
                    "<tr><td>A</td><td>B</td></tr></table>", "caption-effects.xhtml", 360, 480, effect_platform);
                const auto check_effects = [side](const Scene& value) {
                    const auto title = std::find_if(value.anchors.begin(), value.anchors.end(),
                        [](const ElementAnchor& a) { return a.id == "title"; });
                    assert(title != value.anchors.end());
                    bool background = false, border = false, outline = false, shadow = false;
                    for (const auto& command : value.commands) {
                        if ((command.kind != CommandKind::Fill && command.kind != CommandKind::FillPath &&
                             command.kind != CommandKind::StrokePath && command.kind != CommandKind::BoxShadow) ||
                            (command.color != 0xffff0000 && command.color != 0xff000000 &&
                             command.color != 0xffff00ff && command.color != 0xffffa500)) continue;
                        background |= command.color == 0xffff0000;
                        border |= command.color == 0xff000000;
                        outline |= command.color == 0xffff00ff;
                        shadow |= command.kind == CommandKind::BoxShadow && command.color == 0xffffa500;
                        if (std::string_view(side) == "top")
                            assert(command.box.y >= title->bounds.y + title->bounds.height);
                        else assert(command.box.y + command.box.height <= title->bounds.y);
                    }
                    assert(background && border && outline && shadow);
                };
                check_effects(decorated);
                check_effects(deserialize_scene(serialize_scene(decorated)));
            }
        }
        ReplayPlatform inset_platform;
        inset_platform.advance_per_byte = 10;
        const auto inset = layout("<style>*{margin:0;padding:0}body{font:16px/24px serif}"
            "table{border-spacing:0;border-top:24px solid black}caption{text-align:left}</style>"
            "<table><caption id='title'>BookCoreCaption</caption><tr><td id='cell'>A</td><td>B</td>"
            "</tr></table>", "caption-inset.xhtml", 360, 480, inset_platform);
        const auto check_inset = [](const Scene& value) {
            const auto title = std::find_if(value.anchors.begin(), value.anchors.end(),
                [](const ElementAnchor& a) { return a.id == "title"; });
            const auto cell = std::find_if(value.anchors.begin(), value.anchors.end(),
                [](const ElementAnchor& a) { return a.id == "cell"; });
            assert(title != value.anchors.end() && cell != value.anchors.end());
            assert(std::abs(cell->bounds.y - title->bounds.y - title->bounds.height - 24) < .001f);
        };
        check_inset(inset);
        check_inset(deserialize_scene(serialize_scene(inset)));
    }

    // Conditional CJK line-end trim is a layout decision, independent of
    // Android paint. It must not be borrowed at a paragraph/forced-line end
    // where the final paint pass retains the natural punctuation cell.
    {
        auto rows = [](const std::string& content) {
            ReplayPlatform platform;
            platform.advance_per_byte = 20.f / 3; // Deterministic 20px CJK cells.
            const auto scene = layout(
                "<html lang='zh'><style>body{margin:0;font:20px/30px sans-serif}"
                "div{width:90px}</style><body><div>" + content + "</div></body></html>",
                "forced-end.xhtml", 360, 240, platform);
            std::vector<std::pair<float, std::string>> lines;
            for (const auto& command : scene.commands) {
                if (command.kind != CommandKind::Text || command.text.find_first_not_of(" \t\n\r") ==
                    std::string::npos) continue;
                assert(command.box.x >= -.001f && command.box.x + command.box.width <= 90.001f);
                const auto found = std::find_if(lines.begin(), lines.end(), [&](const auto& line) {
                    return std::abs(line.first - command.box.y) < .001f;
                });
                if (found == lines.end()) lines.emplace_back(command.box.y, command.text);
                else found->second += command.text;
            }
            std::vector<std::string> result;
            for (const auto& line : lines) result.push_back(line.second);
            return result;
        };
        assert(rows("中文中文。") == std::vector<std::string>({"中文中", "文。"}));
        assert(rows("中文中文。<br>下一行") == std::vector<std::string>({"中文中", "文。", "下一行"}));
        assert(rows("中文中文。  <span></span><span style='display:none'>续</span>") ==
               std::vector<std::string>({"中文中", "文。"}));
        assert(rows("中文中文。甲") == std::vector<std::string>({"中文中文。", "甲"}));
        assert(rows("中文中文<span style='color:red'>。</span>") ==
               std::vector<std::string>({"中文中", "文。"}));
        assert(rows("中文中文<span style='color:red'>。</span>甲") ==
               std::vector<std::string>({"中文中文。", "甲"}));
    }

    // Package metadata is a fallback. The HTML root remains authoritative and
    // invalid values become unknown instead of an invented locale.
    {
        ReplayPlatform fallback;
        (void)layout("<html><body/></html>", "chapter.xhtml", 320, 480,
                     fallback, {}, "JA_jp");
        assert(!fallback.languages.empty() && fallback.languages.back() == "ja-jp");

        ReplayPlatform overridden;
        (void)layout("<html xml:lang='zh-Hant'><body/></html>", "chapter.xhtml", 320, 480,
                     overridden, {}, "ja-JP");
        assert(!overridden.languages.empty() && overridden.languages.back() == "zh-hant");

        ReplayPlatform invalid;
        (void)layout("<html><body/></html>", "chapter.xhtml", 320, 480,
                     invalid, {}, "not a language");
        assert(!invalid.languages.empty() && invalid.languages.back() == "und");
    }

    // An explicit empty/invalid tag resets the language to unknown, and
    // leaving a nested span restores its parent for both measure and paint.
    {
        LanguagePlatform platform;
        const auto scene = layout(
            "<html xml:lang='JA_jp'><head><style>span:lang(DE){color:#843c27}</style></head>"
            "<body lang=' FR_ca '><div>bodyword</div><p xml:lang='it-IT'>italiano "
            "<span lang='DE_at' xml:lang='pt'>deutsch <i>kind</i></span> "
            "<span lang=''>empty</span> <span lang='en_'>invalid</span> "
            "<span lang='3-GB'>numeric</span> <span lang='not valid'>bad</span> "
            "ancora</p><div>retour</div></body></html>", "language.xhtml", 800, 600, platform, {}, "es");
        const std::vector<LanguagePlatform::Observation> expected = {
            {"bodyword", "fr-ca"}, {"italiano", "it-it"}, {"deutsch", "de-at"}, {"kind", "de-at"},
            {"empty", "und"}, {"invalid", "und"}, {"numeric", "und"}, {"bad", "und"},
            {"ancora", "it-it"}, {"retour", "fr-ca"}};
        for (const auto& item : expected) {
            for (const auto* actual : {&platform.measured, &platform.shaped})
                assert(std::find(actual->begin(), actual->end(), item) != actual->end());
        }
        assert(platform.languages.back() == "ja-jp");
        assert(std::any_of(scene.commands.begin(), scene.commands.end(), [](const Command& command) {
            return command.text == "deutsch" && command.color == 0xff843c27;
        }));
    }

    // Only the chosen break paints U+2010. Its logical address is the
    // original soft hyphen, or an empty range at an automatic break.
    {
        const auto chapter = [](const std::string& body, float width) {
            LanguagePlatform platform;
            return layout("<html lang='ru'><style>body{margin:0;hyphens:auto}</style><body>" +
                body + "</body></html>", "breaks.xhtml", width, 600, platform);
        };
        const auto verify = [](const Scene& scene, const std::string& word,
                               const std::string& prefix, bool manual) {
            SceneTextIndex index(scene);
            const auto hits = index.find_text(word);
            assert(hits.size() == 1 && index.selected_text(hits[0].start, hits[0].end) == word);
            const auto start = hits[0].start;
            const auto end = start.offset + static_cast<std::uint32_t>(prefix.size());
            const auto c = std::find_if(scene.commands.begin(), scene.commands.end(), [&](const Command& c) {
                return c.text == prefix + (manual ? "\xc2\xad" : "") && c.text_node == start.node;
            });
            assert(c != scene.commands.end() && c->source_begin == start.offset);
            assert(c->source_end == end + (manual ? 2 : 0));
            const auto mark = c + 1;
            assert(mark != scene.commands.end() && mark->text == "‐" && !mark->text_node);
            assert(mark->box.y == c->box.y && std::abs(mark->box.x - c->box.x - c->box.width) < .01f);
            assert(c->shaped_text && c->shaped_text->runs.size() == 1);
            const auto& glyphs = c->shaped_text->runs.front().glyphs;
            assert(glyphs.size() >= 2);
            assert(glyphs.front().source_begin == start.offset && glyphs.front().source_end < end);
            assert(glyphs.back().source_end == c->source_end);
            const auto first_end = TextAnchor{start.node, glyphs.front().source_end};
            const auto first = index.selection_geometry(start, first_end);
            assert(first.size() == 1 && first.front().bounds.width == 8);
            assert(index.selected_text(start, first_end) == prefix.substr(0, first_end.offset - start.offset));
        };
        const auto auto_en = chapter("A <span lang='en_US'>hyphenation</span> B", 40);
        const auto auto_de = chapter("<div xml:lang='de'><span>Bücherregal</span></div>", 40);
        const std::string soft = "re\xc2\xad" "construction";
        const auto authored = chapter("<span style='hyphens:manual'>" + soft + "</span>", 96);
        for (bool replay : {false, true}) {
            const auto restore = [replay](const Scene& scene) {
                return replay ? deserialize_scene(serialize_scene(scene)) : scene;
            };
            verify(restore(auto_en), "hyphenation", "hy", false);
            verify(restore(auto_de), "Bücherregal", "Bü", false);
            verify(restore(authored), soft, "re", true);
        }
        const auto no_auto = chapter("<div lang='en'><span lang=''>hyphenation</span>"
            "<span style='hyphens:none'>hyphenation</span></div>", 32);
        for (const auto& c : no_auto.commands) assert(c.text.find("‐") == std::string::npos);
        const auto wide = chapter("<span lang='en'>office</span>", 320);
        for (const auto& c : wide.commands) if (c.kind == CommandKind::Text) {
            assert(c.text.find("‐") == std::string::npos);
            assert(c.shaped_text && c.box.width == c.shaped_text->x_advance);
        }
    }

    // A fresh staged layout performs one authoritative layout and two paint
    // passes. The provisional viewport must be the exact full-scene window;
    // preview paint state must not leak into the complete display list.
    {
        ReplayPlatform platform;
        Scene preview;
        int callbacks = 0;
        const auto html =
            "<style>body{margin:0}.clip{overflow:hidden;opacity:.65}"
            ".row{height:120px;background:#2468ac}</style>"
            "<div class='clip'><div class='row'></div></div>"
            "<div class='row' style='background:#ac6824'></div>"
            "<div class='row' style='background:#68ac24'></div>";
        std::vector<LayoutStage> stages;
        const auto complete = layout_staged(
            html, "staged.xhtml", 320, 180, platform, 0, 150,
            [&](const Scene& scene) { preview = scene; ++callbacks; },
            [&](LayoutStage stage) { stages.push_back(stage); });
        assert(callbacks == 1);
        assert(stages == std::vector<LayoutStage>({
            LayoutStage::HtmlParsed, LayoutStage::DomCreated, LayoutStage::MasterStylesApplied,
            LayoutStage::AttributesParsed, LayoutStage::AuthorStylesParsed, LayoutStage::AuthorStylesApplied,
            LayoutStage::ReaderStylesApplied, LayoutStage::ComputedValuesResolved, LayoutStage::StylesComputed,
            LayoutStage::DocumentCreated, LayoutStage::PreviewLayoutFrontier, LayoutStage::PreviewPaintComplete,
            LayoutStage::LayoutComplete, LayoutStage::FullPaintComplete}));
        assert(preview.width == complete.width);
        assert(preview.height >= 150 && preview.height <= complete.height);
        const auto provisional = project_scene_window(preview, 0, 150);
        const auto expected = project_scene_window(complete, 0, 150);
        assert(!provisional.commands.empty());
        assert(provisional.commands.size() == expected.commands.size());
        for (std::size_t i = 0; i < expected.commands.size(); ++i) {
            const auto& left = provisional.commands[i];
            const auto& right = expected.commands[i];
            assert(left.kind == right.kind && left.box.x == right.box.x &&
                   left.box.y == right.box.y && left.box.width == right.box.width &&
                   left.box.height == right.box.height && left.color == right.color &&
                   left.text == right.text);
        }
        assert(rejects([&] {
            (void)layout_staged(html, "staged.xhtml", 320, 180, platform, 10, 10,
                                [](const Scene&) {});
        }));
        assert(rejects([&] {
            (void)layout_staged(html, "staged.xhtml", 320, 180, platform, -1, 150,
                                [](const Scene&) {});
        }));
        assert(rejects([&] {
            (void)layout_staged(html, "staged.xhtml", 320, 180, platform, 0,
                                std::numeric_limits<float>::infinity(), [](const Scene&) {});
        }));
        assert(rejects([&] {
            (void)layout_staged(html, "staged.xhtml", 320, 180, platform,
                                std::numeric_limits<float>::quiet_NaN(), 150,
                                [](const Scene&) {});
        }));
        // A diagnostics callback must never be required for the preview fast
        // path. A provisional height proves publication preceded later blocks.
        ReplayPlatform without_diagnostics;
        Scene unobserved_preview;
        int unobserved_callbacks = 0;
        const auto unobserved_complete = layout_staged(
            html, "staged.xhtml", 320, 180, without_diagnostics, 0, 150,
            [&](const Scene& scene) { unobserved_preview = scene; ++unobserved_callbacks; });
        assert(unobserved_callbacks == 1);
        assert(unobserved_preview.height < unobserved_complete.height);
        assert(unobserved_preview.height == preview.height);
    }

    // A requested multi-viewport prefix is published in at most two useful
    // stages: one viewport first, then the complete requested prefix. Both
    // are produced by the same authoritative layout and retain final geometry.
    {
        ReplayPlatform platform;
        std::vector<Scene> previews;
        std::string html = "<style>body{margin:0}.row{height:120px}</style>";
        for (int i = 0; i < 8; ++i)
            html += "<div class='row'>progressive" + std::to_string(i) + "</div>";
        const auto complete = layout_staged(
            html, "progressive.xhtml", 320, 180, platform, 0, 450,
            [&](const Scene& scene) { previews.push_back(scene); });
        assert(previews.size() == 2);
        assert(previews[0].height >= 180 && previews[1].height >= 450);
        assert(previews[0].commands.size() < previews[1].commands.size());
        assert(previews[1].commands.size() < complete.commands.size());
        for (const auto& preview : previews) {
            for (const auto& command : preview.commands) {
                if (command.kind == CommandKind::Clip ||
                    command.kind == CommandKind::ClipPath ||
                    command.kind == CommandKind::Restore ||
                    command.kind == CommandKind::OpacityBegin ||
                    command.kind == CommandKind::OpacityEnd) continue;
                const auto exact = std::find_if(complete.commands.begin(), complete.commands.end(),
                    [&](const auto& full) {
                        return full.kind == command.kind && full.text == command.text &&
                            full.box.x == command.box.x && full.box.y == command.box.y &&
                            full.box.width == command.box.width &&
                            full.box.height == command.box.height &&
                            full.text_node == command.text_node &&
                            full.source_begin == command.source_begin &&
                            full.source_end == command.source_end;
                    });
                assert(exact != complete.commands.end());
            }
        }
    }

    // Computing text styles must not eagerly measure the rest of the chapter.
    // Widths are resolved by the formatting context that actually consumes them;
    // hidden text is retained semantically but never needs glyph geometry.
    {
        ReplayPlatform platform;
        platform.advance_per_byte = 5;
        std::string html = "<style>body{margin:0}div{height:200px}</style>"
                           "<div>frontierword</div>";
        for (int i = 0; i < 100; ++i)
            html += "<div>tailword" + std::to_string(i) + "</div>";
        html += "<div style='display:none'>unpaintedword</div>";
        bool computed_before_measurement = false;
        bool preview_before_tail_measurement = false;
        const auto has_measured = [&](const std::string& prefix) {
            return std::any_of(platform.measurements.begin(), platform.measurements.end(),
                [&](const auto& value) { return value.find(prefix) != std::string::npos; });
        };
        const auto complete = layout_staged(
            html, "lazy-text.xhtml", 320, 180, platform, 0, 150,
            [&](const Scene&) {
                assert(has_measured("frontierword"));
                assert(!has_measured("tailword"));
                preview_before_tail_measurement = true;
            }, [&](LayoutStage stage) {
                if (stage == LayoutStage::ComputedValuesResolved ||
                    stage == LayoutStage::StylesComputed) {
                    assert(!has_measured("frontierword"));
                    assert(!has_measured("tailword"));
                    computed_before_measurement = true;
                }
            });
        assert(computed_before_measurement && preview_before_tail_measurement);
        assert(has_measured("tailword99"));
        assert(!has_measured("unpaintedword"));
        assert(complete.height >= 200 * 101);
        const auto frontier = std::find_if(complete.commands.begin(), complete.commands.end(),
            [](const auto& command) { return command.kind == CommandKind::Text &&
                                            command.text == "frontierword"; });
        assert(frontier != complete.commands.end() && frontier->box.width == 60);
        const auto tail = std::find_if(complete.commands.begin(), complete.commands.end(),
            [](const auto& command) { return command.kind == CommandKind::Text &&
                                            command.text == "tailword99"; });
        assert(tail != complete.commands.end() && tail->box.width == 50);
    }

    // Nested chapter-wide wrappers must publish before measuring later blocks,
    // without losing pending margin collapse, padding or parent auto margins.
    for (const auto& wrapper_style : {
            "", "margin-top:36px", "padding:13px 19px", "width:240px;margin:0 auto",
            "opacity:.65", "margin-left:17px;padding-top:12px"}) {
        ReplayPlatform platform;
        platform.advance_per_byte = 5;
        std::string html = "<style>body{margin:8px}.heading{margin:48px 0 0;height:200px}</style>"
            "<div style='" + std::string(wrapper_style) + "'><div><div class='heading'>frontierword</div>";
        for (int i = 0; i < 100; ++i)
            html += "<div style='height:80px'>nestedtail" + std::to_string(i) + "</div>";
        html += "</div></div><div>outsidefuture</div>";
        Scene preview;
        bool before_tail = false;
        const auto complete = layout_staged(html, "nested.xhtml", 320, 180, platform, 0, 150,
            [&](const Scene& scene) {
                preview = scene;
                before_tail = std::find(platform.measurements.begin(), platform.measurements.end(),
                                        "nestedtail99") == platform.measurements.end();
            });
        assert(before_tail && preview.height < complete.height);
        const auto projected = project_scene_window(preview, 0, 150);
        const auto expected = project_scene_window(complete, 0, 150);
        assert(!projected.commands.empty() && projected.commands.size() == expected.commands.size());
        for (std::size_t i = 0; i < expected.commands.size(); ++i) {
            const auto& a = projected.commands[i];
            const auto& b = expected.commands[i];
            assert(a.kind == b.kind && a.text == b.text && a.color == b.color);
            // Opacity save-layer bounds include all descendant ink, including
            // offscreen tail ink in the complete scene. Content geometry must
            // be exact; the Android test also compares actual viewport pixels.
            if (a.kind == CommandKind::OpacityBegin || a.kind == CommandKind::OpacityEnd) continue;
            assert(
                   a.box.x == b.box.x && a.box.y == b.box.y &&
                   a.box.width == b.box.width && a.box.height == b.box.height);
        }
    }
    // Inside boxes whose paint or position depends on their end, the first
    // screen is still exactly what the finished chapter shows there.
    for (const auto& wrapper_style : {
            "background:#2468ac", "background:linear-gradient(red,blue)",
            "border:2px solid red", "overflow:hidden", "height:160px",
            "column-count:2", "position:relative;left:12px", "float:left;width:240px",
            "box-shadow:0 0 4px red", "border-radius:12px;background:#2468ac"}) {
        ReplayPlatform platform;
        platform.advance_per_byte = 5;
        std::string html = "<style>body{margin:0}</style><div style='" + std::string(wrapper_style) + "'>";
        for (int i = 0; i < 12; ++i)
            html += "<div style='height:80px'>guardtail" + std::to_string(i) + "</div>";
        html += "</div>";
        const auto shown = [](const Scene& scene) {
            auto window = project_scene_window(scene, 0, 150).commands;
            // One fill per part of a box: compare what is drawn on it.
            std::erase_if(window, [](const Command& c) { return c.kind != CommandKind::Text; });
            return window;
        };
        std::vector<Command> first;
        const auto complete = layout_staged(html, "guarded.xhtml", 320, 180, platform, 0, 150,
                                            [&](const Scene& scene) { first = shown(scene); });
        const auto expected = shown(complete);
        for (std::size_t i = 0; i < first.size(); ++i)
            assert(first[i].text == expected.at(i).text && first[i].box.x == expected[i].box.x &&
                   first[i].box.y == expected[i].box.y);
        assert(first.empty() || first.size() == expected.size());
    }

    // CJK document language alone does not require measuring an ideograph for
    // every word/glyph. Reference-em work is needed only when spacing changes.
    {
        const auto latin_prefix = std::string(64 * 1024, 'A');
        assert(!has_cjk_typographic_context(latin_prefix));
        assert(has_cjk_typographic_context(latin_prefix + "𠀀"));
        assert(!may_need_cjk_spacing(latin_prefix + "漢字é👩‍👩‍👧‍👦"));
        assert(may_need_cjk_spacing(latin_prefix + "“"));
        assert(cjk_closing_spacing_boundary("甲，", "《乙"));
        assert(!cjk_closing_spacing_boundary("甲，", "《乙", false));
        assert(cjk_opening_spacing_boundary("甲，", "《乙"));
        assert(!cjk_opening_spacing_boundary("甲", "《乙"));
        assert(cjk_line_end_spacing_boundary("甲”"));
        assert(!cjk_line_end_spacing_boundary("甲"));
        for (const auto& content : {"reader", "普通汉字正文", "漢字かなカナ", "👩‍👩‍👧‍👦é"}) {
            ReplayPlatform platform;
            (void)layout("<html lang='zh'><body>" + std::string(content) + "</body></html>",
                         "plain.xhtml", 320, 180, platform);
            assert(std::find(platform.measurements.begin(), platform.measurements.end(),
                             "水") == platform.measurements.end());
        }
        // Actual punctuation still requests the reference em. The optimization
        // cannot remove fullwidth quote normalization or boundary compression.
        for (const auto& content : {"“引文”", "甲，《乙", "甲”（乙", "甲·乙"}) {
            ReplayPlatform platform;
            (void)layout(
                "<html lang='zh'><body>" + std::string(content) + "</body></html>",
                "punctuation.xhtml", 320, 180, platform);
            const bool requested_em = std::find(platform.measurements.begin(), platform.measurements.end(),
                                                 "水") != platform.measurements.end();
            if (!requested_em) std::cerr << "Missing punctuation em measurement: " << content << '\n';
            assert(requested_em);
        }
    }

    Scene source;
    source.width = 412.5F;
    source.height = 8192.25F;
    source.fragmentation_breaks = {
        {0, FragmentationRule::Allow},
        {640.25F, FragmentationRule::Avoid},
		{700.25F, FragmentationRule::Prohibit},
        {source.height, FragmentationRule::Force, FragmentationPageSide::Verso},
    };
    source.font_faces.push_back({"Guide Serif", 700, true,
        {{"OEBPS/Fonts/guide.ttf", false}, {"Noto Serif", true}}});
    source.fonts.push_back({17, {"Guide Serif", "serif"}, 19.5F, 700, true, 0, .25F,
                            {{0x6c696761U, 0}, {0x6c696761U, 1}, {0x6b65726eU, 0}}});
    source.warnings = {"missing optional author font"};
    source.svgs.push_back({"inline-svg:0", "<svg viewBox='0 0 1 1'/>", "OEBPS/Text/a.xhtml"});
    source.text_nodes.push_back({7, "xxA中yy", 128, 145});
    source.anchors.push_back({"chapter-2", {12.5F, 640.25F, 180.0F, 31.5F}, true,
                              "A referenced note"});
    source.links.push_back({"chapter-3.xhtml#intro", {15, 90, 72, 20}, false, 1});
    source.horizontal_scroll_regions.push_back({1, 0, {0, 0, 100, 100}, 300});
    source.media_regions.push_back({"Media/voice.mp3", "audio/mpeg", {18, 116, 64, 32},
                                    MediaKind::Audio, true, false, true, false, 1});
    source.media_regions.back().alternative_sources = {
        {"Media/voice.ogg", "audio/ogg"},
        {"Media/voice.wav", "audio/wav"},
    };

    auto shaped = std::make_shared<ShapedText>();
    shaped->font_size = 19.5F;
    shaped->x_advance = 42.25F;
    PositionedGlyphRun run;
    run.font = {"/system/fonts/NotoSerifCJK-Regular.ttc", 2, 700, true,
                {{0x77676874U, 650.0F}}};
    run.source_begin = 2;
    run.source_end = 6;
    run.right_to_left = false;
    run.glyphs = {
        {120, 2, 3, 0, 0, 18.0F, 0},
        {121, 3, 6, 18.0F, -.5F, 24.25F, 0},
    };
    shaped->runs.push_back(run);

    Command text{};
    text.kind = CommandKind::Text;
    text.box = {10.25F, 20.5F, 42.25F, 24.0F};
    text.color = 0xFF123456U;
    text.font = 17;
    text.text = "A中";
    text.text_node = 7;
    text.source_begin = 2;
    text.source_end = 6;
    text.text_offset_x = -8;
    text.text_x = 10.25F;
    text.text_baseline = 39.5F;
    text.shaped_text = shaped;
    text.scroll_region = 1;
    source.commands.push_back(text);

    auto gradient = std::make_shared<Gradient>();
    gradient->geometry = {0, 0, 100, 50};
    gradient->offsets = {0, .5F, 1};
    gradient->colors = {0xFFFF0000U, 0x8000FF00U, 0xFF0000FFU};
    gradient->repeat = true;
    Command shape{};
    shape.kind = CommandKind::LinearGradient;
    shape.box = {2, 4, 100, 50};
    shape.image_source = {.1F, .2F, .7F, .6F};
    shape.path = {0, 2, 4, 1, 8, 16, 3};
    shape.stroke_width = 1.25F;
    shape.dashes = {2, 3};
    shape.round_caps = true;
    shape.gradient = gradient;
    shape.blur_radius = 6.5F;
    source.commands.push_back(shape);

    const auto bytes = serialize_scene(source);
    // The complete size and FNV checksum cover every payload byte.
    static_assert(scene_cache_version == 38);
	assert(bytes.size() == 1065);
	constexpr std::array<std::uint8_t, 8> checksum = {
		0xfa, 0xec, 0x4d, 0xd7, 0xe5, 0x8c, 0x55, 0xcf,
	};
	assert(std::equal(checksum.begin(), checksum.end(), bytes.begin() + 16));
    assert(bytes.size() > 24);
    auto restored = deserialize_scene(bytes);
    assert(serialize_scene(restored) == bytes);
    assert(!restored.footnotes_in_flow);
    {
        auto cell = restored;
        auto& c = cell.commands.front();
        assert(c.shaped_text && c.shaped_text->x_advance > c.shaped_text->font_size);
        c.box.width = c.box.height = c.shaped_text->font_size;
        c.text_scale_x = c.box.width / c.shaped_text->x_advance;
        assert(rejects([&] { (void)serialize_scene(cell); }));
        c.text_axis = TextAxis::VerticalCombined;
        const auto data = serialize_scene(cell);
        const auto decoded = deserialize_scene(data);
        assert(data.size() == bytes.size() + 4 && serialize_scene(decoded) == data);
        assert(decoded.commands.front().text_axis == TextAxis::VerticalCombined &&
               decoded.commands.front().text_scale_x == c.text_scale_x);
        // Locate the four additional bytes using the unchanged suffix of
        // the next command. Decoder validation also runs after re-signing.
        auto bad = data;
        const auto offset = std::mismatch(bytes.rbegin(), bytes.rend(), data.rbegin()).first - bytes.rbegin();
        const auto scale_end = bad.size() - offset;
        assert(scale_end > 28 && scale_end < bad.size());
        std::fill_n(bad.begin() + scale_end - 4, 4, 0);
        resign(bad);
        assert(rejects([&] { (void)deserialize_scene(bad); }));
        for (float scale : {0.f, -1.f, 1.f, 2.f, std::numeric_limits<float>::quiet_NaN()}) {
            c.text_scale_x = scale;
            assert(rejects([&] { (void)serialize_scene(cell); }));
        }
        c.text_axis = TextAxis::MathStretch;
        c.box.height = 75;
        c.box.width = 12;
        c.text_scale_x = c.box.width / c.shaped_text->x_advance;
        const auto stretched = serialize_scene(cell);
        auto math = deserialize_scene(stretched);
        assert(stretched.size() == data.size() && serialize_scene(math) == stretched);
        assert(math.commands[0].text_axis == TextAxis::MathStretch &&
               math.commands[0].text_scale_x == c.text_scale_x);
        bad = stretched;
        std::fill_n(bad.begin() + scale_end - 4, 4, 0);
        resign(bad);
        assert(rejects([&] { (void)deserialize_scene(bad); }));
        c.box.width = 11;
        assert(rejects([&] { (void)serialize_scene(cell); }));
        c.box.width = 14;
        auto wrong = std::make_shared<ShapedText>(*c.shaped_text);
        c.shaped_text = wrong;
        wrong->y_advance = 1;
        assert(rejects([&] { (void)serialize_scene(cell); }));
        wrong->y_advance = 0;
        wrong->runs.front().glyphs.clear();
        assert(rejects([&] { (void)serialize_scene(cell); }));
        c.shaped_text.reset();
        assert(rejects([&] { (void)serialize_scene(cell); }));
    }
    {
        auto placed = restored;
        placed.footnotes_in_flow = true;
        const auto round_trip = deserialize_scene(serialize_scene(placed));
        assert(round_trip.footnotes_in_flow);
        assert(project_scene_window(round_trip, 0, 100).footnotes_in_flow);
    }
    assert(restored.width == source.width && restored.height == source.height);
    assert(restored.fragmentation_breaks == source.fragmentation_breaks);
    assert(restored.horizontal_scroll_regions == source.horizontal_scroll_regions);
    assert(restored.media_regions == source.media_regions);
    assert(project_scene_window(restored, 0, 100).media_regions.empty());
    assert(project_scene_window(restored, 100, 180).media_regions == source.media_regions);
    for (const auto invalid : {0, 1, 2, 3}) {
        auto candidate = source;
        if (invalid == 0) candidate.media_regions[0].source.clear();
        if (invalid == 1) candidate.media_regions[0].bounds.width = 0;
        if (invalid == 2) candidate.media_regions[0].kind = static_cast<MediaKind>(2);
        if (invalid == 3) candidate.media_regions[0].scroll_region = 2;
        assert(rejects([&] { (void)serialize_scene(candidate); }));
    }
    for (const auto invalid : {0, 1, 2}) {
        auto candidate = source;
        if (invalid == 0) candidate.media_regions[0].alternative_sources[0].source.clear();
        if (invalid == 1) candidate.media_regions[0].alternative_sources[0].source.assign(64 * 1024 + 1, 'x');
        if (invalid == 2) candidate.media_regions[0].alternative_sources.resize(32);
        assert(rejects([&] { (void)serialize_scene(candidate); }));
    }
    assert(project_scene_window(restored, 0, 240).fragmentation_breaks == source.fragmentation_breaks);
    assert(restored.font_faces.size() == 1 && restored.font_faces[0].family == "Guide Serif");
    assert(restored.font_faces[0].unicode_ranges == source.font_faces[0].unicode_ranges);
    auto ranged_scene = source;
    ranged_scene.font_faces[0].unicode_ranges = {{0x20, 0x7f}, {0x3000, 0x9fff}, {0x20000, 0x2a6df}};
    const auto ranged_bytes = serialize_scene(ranged_scene);
    assert(deserialize_scene(ranged_bytes).font_faces[0].unicode_ranges == ranged_scene.font_faces[0].unicode_ranges);
    assert(project_scene_window(ranged_scene, 0, 240).font_faces[0].unicode_ranges == ranged_scene.font_faces[0].unicode_ranges);
    for (const auto invalid : std::vector<std::vector<bookcore::UnicodeRange>>{
        {}, {{0x80, 0x7f}}, {{0, 0x110000}}, {{0, 0x7f}, {0x80, 0x100}}, {{0x3000, 0x9fff}, {0, 0x7f}}}) {
        ranged_scene.font_faces[0].unicode_ranges = invalid;
        assert(rejects([&] { (void)serialize_scene(ranged_scene); }));
    }
    assert(restored.font_faces[0].sources.size() == 2 && restored.font_faces[0].sources[1].local);
    assert(restored.fonts.size() == 1 && restored.fonts[0].id == 17);
    assert(restored.fonts[0].families == source.fonts[0].families);
    assert(restored.fonts[0].letter_spacing == .25F);
    assert(restored.fonts[0].features == source.fonts[0].features);
    assert(!restored.fonts[0].oblique && restored.fonts[0].oblique_angle == 0);
    assert(restored.fonts[0].synthesis == synthesis_all);
    for (unsigned flags = 0; flags <= 255; ++flags) {
        auto candidate = source;
        candidate.fonts[0].synthesis = static_cast<std::uint8_t>(flags);
        if (valid_synthesis(flags)) {
            auto read = deserialize_scene(serialize_scene(candidate));
            assert(read.fonts[0].synthesis == flags);
            ReplayPlatform platform;
            rebind_scene_fonts(read, platform);
            assert(platform.rebound_synthesis == flags);
        } else {
            assert(rejects([&] { (void)serialize_scene(candidate); }));
            // Resign independently so a checksum error cannot hide a missing
            // reader-side permission validation. Version-10 golden byte offset: 171.
            auto corrupt_font = bytes;
            corrupt_font[171] = static_cast<std::uint8_t>(flags);
            resign(corrupt_font);
            assert(rejects([&] { (void)deserialize_scene(corrupt_font); }));
        }
    }
    for (const auto& [css, expected] : std::vector<std::pair<std::string, unsigned>>{
        {"font-synthesis:none", 0}, {"font-synthesis:weight", 1},
        {"font-synthesis:style", 6}, {"font-synthesis:position small-caps", 24},
        {"font-synthesis-style:oblique-only", 29},
        {"font-synthesis:none;font-synthesis-weight:auto", 1},
        {"font-synthesis:none!important;font-synthesis-weight:auto", 0}}) {
        ReplayPlatform platform;
        auto scene = layout("<html><style>body{font:16px serif;" + css +
            "}</style><body>AB</body></html>", "controls.xhtml", 360, 180, platform);
        const auto command = std::find_if(scene.commands.begin(), scene.commands.end(),
            [](const Command& value) { return value.kind == CommandKind::Text && value.text == "AB"; });
        assert(command != scene.commands.end());
        const auto font = std::find_if(scene.fonts.begin(), scene.fonts.end(),
            [&](const FontDefinition& value) { return value.id == command->font; });
        assert(font != scene.fonts.end() && font->synthesis == expected);
    }
    for (const auto angle : {-90.f, -20.f, 0.f, 14.f, 36.f, 90.f}) {
        auto angled = source;
        angled.fonts[0].oblique = true;
        angled.fonts[0].oblique_angle = angle;
        auto read = deserialize_scene(serialize_scene(angled));
        assert(read.fonts[0].oblique && read.fonts[0].oblique_angle == angle);
        ReplayPlatform platform;
        rebind_scene_fonts(read, platform);
        assert(platform.rebound_oblique && platform.rebound_angle == angle);
    }
    for (const auto angle : {-91.f, 91.f, std::numeric_limits<float>::infinity(),
                             std::numeric_limits<float>::quiet_NaN()}) {
        auto invalid = source;
        invalid.fonts[0].oblique = true;
        invalid.fonts[0].oblique_angle = angle;
        assert(rejects([&] { (void)serialize_scene(invalid); }));
    }
    auto invalid_style = source;
    invalid_style.fonts[0].oblique_angle = 14;
    assert(rejects([&] { (void)serialize_scene(invalid_style); }));
	auto invalid_link_region = source;
	invalid_link_region.links[0].scroll_region = 2;
	assert(rejects([&] { (void)serialize_scene(invalid_link_region); }));
    assert(restored.text_nodes.size() == 1 && restored.text_nodes[0].id == 7);
    assert(restored.text_nodes[0].text == "xxA中yy");
    assert(restored.anchors.size() == 1 && restored.anchors[0].id == "chapter-2");
    assert(restored.anchors[0].bounds.y == 640.25F);
    assert(restored.anchors[0].footnote && restored.anchors[0].footnote_text == "A referenced note");
    assert(restored.links.size() == 1 && restored.links[0].href == "chapter-3.xhtml#intro");
	assert(restored.links[0].scroll_region == 1);
	assert(restored.commands.size() == 2);
    const auto& restored_text = restored.commands[0];
    assert(restored_text.kind == CommandKind::Text && restored_text.text == "A中");
    assert(restored_text.text_offset_x == -8);
    assert(restored_text.text_x == 10.25F && restored_text.text_baseline == 39.5F);
    assert(restored_text.text_node == 7 && restored_text.source_begin == 2 && restored_text.source_end == 6);
    assert(restored_text.shaped_text && restored_text.shaped_text->runs.size() == 1);
    assert(restored_text.shaped_text->runs[0].font.collection_index == 2);
    assert(restored_text.shaped_text->runs[0].font.axes[0].tag == 0x77676874U);
    assert(restored_text.shaped_text->runs[0].glyphs.size() == 2);
    assert(restored_text.shaped_text->runs[0].glyphs[1].x_advance == 24.25F);
    assert(restored_text.shaped_text->runs[0].glyphs[1].source_begin == 3);
    const auto& restored_shape = restored.commands[1];
    assert(restored_shape.gradient && restored_shape.gradient->repeat);
    assert(restored_shape.gradient->colors == gradient->colors);
    assert(restored_shape.path == shape.path && restored_shape.dashes == shape.dashes);
    assert(restored.warnings == source.warnings);
    assert(restored.svgs.size() == 1 && restored.svgs[0].base == "OEBPS/Text/a.xhtml");

    const auto clusters = text_clusters(restored);
    assert(clusters.size() == 2);
    assert(clusters[0].begin == TextAnchor({7, 2}) && clusters[0].end == TextAnchor({7, 3}));
    assert(clusters[0].bounds.x == 10.25F && clusters[0].bounds.width == 18.0F);
    const auto leading = hit_test_text(restored, 12.0F, 25.0F, 8.0F);
    const auto trailing = hit_test_text(restored, 27.0F, 25.0F, 8.0F);
    assert(leading && leading->anchor == TextAnchor({7, 2}));
    assert(trailing && trailing->anchor == TextAnchor({7, 3}));
    assert(!hit_test_text(restored, 300.0F, 300.0F, 8.0F));
    const auto selected = selection_boxes(restored, {7, 2}, {7, 6});
    assert(selected.size() == 1 && selected[0].x == 10.25F && selected[0].width == 42.25F);
    const auto latin_word = word_range(restored, {7, 2}, {7, 3});
    const auto han_word = word_range(restored, {7, 3}, {7, 6});
    assert(latin_word && *latin_word == TextRange({{7, 0}, {7, 3}}));
    assert(han_word && *han_word == TextRange({{7, 3}, {7, 6}}));

    Scene words;
    words.text_nodes.push_back({2, "reader's log 你好", 0, 0});
    const auto segments = word_ranges(words, 2);
    assert(segments == word_ranges(words.text_nodes.front()));
    assert(word_ranges(words, 999).empty());
    assert(word_ranges(TextNode{17, "", 0, 0}).empty());
    for (const auto& text : {"office é", "汉𠀀字", "אב العربية", "👩‍👩‍👧‍👦 xyz"}) {
        Scene node_scene;
        node_scene.text_nodes.push_back({300, text, 0, 0});
        assert(word_ranges(node_scene, 300) == word_ranges(node_scene.text_nodes.front()));
    }
    assert(std::find(segments.begin(), segments.end(),
                     TextRange{{2, 0}, {2, 8}}) != segments.end());
    assert(std::find(segments.begin(), segments.end(),
                     TextRange{{2, 9}, {2, 12}}) != segments.end());
    // UAX #29 deliberately treats each Han ideograph as its own word.
    assert(std::find(segments.begin(), segments.end(),
                     TextRange{{2, 13}, {2, 16}}) != segments.end());

    // Durable selectors retain the fast DOM address in an unchanged scene,
    // then recover from node splitting/renumbering without layout geometry.
    Scene quote_scene;
    quote_scene.text_nodes = {
        {1, "alpha intro ", 0, 0},
        {2, "target text", 0, 0},
        {3, " tail omega", 0, 0},
    };
    const auto quote = capture_text_quote(quote_scene, {{2, 0}, {2, 11}}, 16, 64);
    assert(quote && quote->exact == "target text" && quote->exact_complete);
    const auto same_quote = resolve_text_quote(quote_scene, *quote);
    assert(same_quote && same_quote->match == TextQuoteMatch::Hint &&
           same_quote->range == TextRange({{2, 0}, {2, 11}}));
    const auto encoded_quote = serialize_text_quote_selector(*quote);
    const auto decoded_quote = deserialize_text_quote_selector(encoded_quote);
    assert(decoded_quote && *decoded_quote == *quote);
    auto truncated_quote = encoded_quote;
    truncated_quote.pop_back();
    assert(!deserialize_text_quote_selector(truncated_quote));
    auto unknown_quote = encoded_quote;
    unknown_quote[3] = 2;
    assert(!deserialize_text_quote_selector(unknown_quote));

    Scene repartitioned;
    repartitioned.text_nodes = {
        {20, "alpha ", 0, 0},
        {21, "intro target ", 0, 0},
        {22, "text tail omega", 0, 0},
    };
    const auto moved_quote = resolve_text_quote(repartitioned, *quote);
    assert(moved_quote && moved_quote->match == TextQuoteMatch::Exact &&
           moved_quote->range == TextRange({{21, 6}, {22, 4}}));

    // If selected text is edited, the independent outer contexts still move
    // both endpoints. This is intentionally lower confidence than exact text.
    Scene edited;
    edited.text_nodes = {
        {31, "alpha intro target bright ", 0, 0},
        {32, "text tail omega", 0, 0},
    };
    const auto edited_quote = resolve_text_quote(edited, *quote);
    assert(edited_quote && edited_quote->match == TextQuoteMatch::Context &&
           edited_quote->range == TextRange({{31, 12}, {32, 4}}));

    // Repeated quotations are disambiguated by bounded context, not by taking
    // the first occurrence as a browser-string search would.
    Scene repeated;
    repeated.text_nodes = {{41, "target text noise alpha intro target text tail omega", 0, 0}};
    const auto repeated_quote = resolve_text_quote(repeated, *quote);
    assert(repeated_quote && repeated_quote->match == TextQuoteMatch::Exact &&
           repeated_quote->range == TextRange({{41, 30}, {41, 41}}));

    // Reusing a node id and byte offset can leave the exact quote intact in
    // the wrong paragraph. Exercise real DOM splitting, reflow and BQA1 storage.
    {
        ReplayPlatform platform;
        const auto chapter = [&](const std::string& body, float width) {
            return layout("<html><body><p>引言</p>" + body + "</body></html>",
                          "chapter.xhtml", width, 640, platform);
        };
        const std::string target = "<p>乙章：春天来了，江水暖了。</p>";
        const auto original = chapter(target, 360);
        const SceneTextIndex source(original);
        const auto captured = source.capture_selector(source.find_text("春天来了").at(0));
        assert(captured);
        const auto saved = deserialize_text_quote_selector(serialize_text_quote_selector(*captured));
        assert(saved);
        const auto changed = chapter("<p>甲章：春天来了，花开了。</p>" + target, 720);
        const SceneTextIndex index(changed);
        const auto hits = index.find_text("春天来了");
        assert(hits.size() == 2 && hits[0] == TextRange({saved->start.hint, saved->end.hint}));
        const auto restored = index.resolve_selector(*saved);
        assert(restored && restored->match == TextQuoteMatch::Exact && restored->range == hits[1]);
    }

    const auto point = capture_text_quote(quote_scene, {{2, 6}, {2, 6}}, 12, 64);
    assert(point && point->exact.empty() && point->exact_complete);
    const auto moved_point = resolve_text_quote(repartitioned, *point);
    assert(moved_point && moved_point->match == TextQuoteMatch::Context &&
           moved_point->range == TextRange({{21, 12}, {21, 12}}));

    // Very large selections have bounded storage but retain endpoint recovery.
    const auto bounded = capture_text_quote(quote_scene, {{1, 6}, {3, 5}}, 16, 4);
    assert(bounded && bounded->exact.empty() && !bounded->exact_complete);
    const auto bounded_moved = resolve_text_quote(repartitioned, *bounded);
    assert(bounded_moved && bounded_moved->match == TextQuoteMatch::Context &&
           bounded_moved->range == TextRange({{21, 0}, {22, 9}}));
    assert(!capture_text_quote(quote_scene, {{2, 1}, {2, 0}}));
    Scene unicode_anchor;
    unicode_anchor.text_nodes = {{1, "A中B", 0, 0}};
    assert(!capture_text_quote(unicode_anchor, {{1, 2}, {1, 4}}));

    Scene rtl_scene;
    rtl_scene.text_nodes.push_back({1, "אב", 0, 4});
    auto rtl_shape = std::make_shared<ShapedText>();
    PositionedGlyphRun rtl_run;
    rtl_run.font = run.font;
    rtl_run.source_begin = 0; rtl_run.source_end = 4; rtl_run.right_to_left = true;
    // Visual-left glyph addresses the logical end, visual-right the beginning.
    rtl_run.glyphs = {{2, 2, 4, 0, 0, 10, 0}, {1, 0, 2, 10, 0, 10, 0}};
    rtl_shape->runs.push_back(rtl_run);
    Command rtl{};
    rtl.kind = CommandKind::Text; rtl.box = {50, 10, 20, 20}; rtl.font = 17;
    rtl.text = "אב"; rtl.text_node = 1; rtl.source_begin = 0; rtl.source_end = 4;
    rtl.shaped_text = rtl_shape; rtl_scene.commands.push_back(rtl);
    const auto rtl_left = hit_test_text(rtl_scene, 51, 15, 2);
    const auto rtl_right = hit_test_text(rtl_scene, 69, 15, 2);
    assert(rtl_left && rtl_left->anchor == TextAnchor({1, 4}));
    assert(rtl_right && rtl_right->anchor == TextAnchor({1, 0}));

    Scene trimmed_scene;
    trimmed_scene.text_nodes.push_back({1, "（", 0, 3});
    auto trimmed_shape = std::make_shared<ShapedText>();
    PositionedGlyphRun trimmed_run;
    trimmed_run.font = run.font; trimmed_run.source_end = 3;
    trimmed_run.glyphs = {{123, 0, 3, 0, 0, 16, 0}};
    trimmed_shape->runs.push_back(trimmed_run);
    Command trimmed{};
    trimmed.kind = CommandKind::Text; trimmed.box = {56, 0, 8, 24};
    trimmed.text = "（"; trimmed.text_node = 1; trimmed.source_end = 3;
    trimmed.text_offset_x = -8; trimmed.shaped_text = trimmed_shape;
    trimmed_scene.commands.push_back(trimmed);
    const auto trimmed_clusters = text_clusters(trimmed_scene);
    assert(trimmed_clusters.size() == 1 && trimmed_clusters[0].bounds.x == 56 &&
           trimmed_clusters[0].bounds.width == 8);
    const auto trimmed_selection = selection_boxes(trimmed_scene, {1, 0}, {1, 3});
    assert(trimmed_selection.size() == 1 && trimmed_selection[0].width == 8);
    assert(hit_test_text(trimmed_scene, 57, 10, 2)->caret.x == 56);
    assert(hit_test_text(trimmed_scene, 63, 10, 2)->caret.x == 64);

    // One persistent native interaction index owns the authoritative source
    // semantics. It preserves soft-wrap affinity and independently scrolling
    // table coordinates without rebuilding clusters for every pointer move.
    Scene indexed_scene;
    indexed_scene.text_nodes = {
        {1, "ab", 0, 2},
        {2, "中c", 2, 6},
    };
    const auto coarse_text = [](std::uint32_t node, std::uint32_t begin,
                                std::uint32_t end, Box box,
                                std::uint32_t scroll_region = 0) {
        Command command{};
        command.kind = CommandKind::Text;
        command.text_node = node;
        command.source_begin = begin;
        command.source_end = end;
        command.box = box;
        command.scroll_region = scroll_region;
        return command;
    };
    indexed_scene.commands = {
        coarse_text(1, 0, 1, {10, 10, 10, 10}),
        coarse_text(1, 1, 2, {10, 30, 10, 10}),
        coarse_text(2, 0, 3, {25, 30, 10, 10}, 1),
        coarse_text(2, 3, 4, {35, 30, 10, 10}, 1),
    };
    SceneTextIndex interaction(indexed_scene);
    assert(interaction.cluster_count() == 4);
    const auto table_hit = interaction.hit_test(26, 35, 2, 1);
    assert(table_hit && table_hit->cluster_begin == TextAnchor({2, 0}) &&
           table_hit->scroll_region == 1);
    const auto document_hit = interaction.hit_test(26, 35, 20, 0);
    assert(document_hit && document_hit->cluster_begin == TextAnchor({1, 1}) &&
           document_hit->scroll_region == 0);
    assert(!interaction.hit_test(26, 35, 2, 0));
    const auto downstream = interaction.caret_geometry({1, 1});
    const auto upstream = interaction.caret_geometry({1, 1}, true);
    assert(downstream && downstream->bounds.x == 10 && downstream->bounds.y == 30);
    assert(upstream && upstream->bounds.x == 20 && upstream->bounds.y == 10);
    const auto node_boundary = interaction.caret_geometry({2, 0}, true);
    assert(node_boundary && node_boundary->bounds.x == 20 && node_boundary->bounds.y == 30);
    const auto next_node = interaction.caret_geometry({2, 0});
    assert(next_node && next_node->bounds.x == 25 && next_node->scroll_region == 1);
    Scene search_boundary_scene;
    search_boundary_scene.text_nodes = {{1, "太平广记", 0, 12}, {2, "\n", 12, 13}};
    search_boundary_scene.commands = {coarse_text(1, 0, 12, {20, 40, 80, 20})};
    SceneTextIndex search_boundary(search_boundary_scene);
    const auto boundary_matches = search_boundary.find_text("太平广记");
    assert(boundary_matches.size() == 1 && boundary_matches[0].end == TextAnchor({2, 0}));
    assert(search_boundary.selected_text(boundary_matches[0].start, boundary_matches[0].end) == "太平广记");
    const auto boundary_end = search_boundary.caret_geometry(boundary_matches[0].end, true);
    assert(boundary_end && boundary_end->bounds.x == 100 && boundary_end->bounds.y == 40);
    assert(!search_boundary.caret_geometry({999, 0}, true));
    Scene coarse_anchor_scene;
    coarse_anchor_scene.text_nodes = {{1, "reading 中文 hidden", 0, 21}};
    coarse_anchor_scene.commands = {
        coarse_text(1, 0, 7, {20, 40, 70, 20}, 3),
        coarse_text(1, 8, 14, {100, 40, 40, 20}, 3),
    };
    SceneTextIndex coarse_anchors(coarse_anchor_scene);
    const auto inside_word = coarse_anchors.caret_geometry({1, 3});
    const auto inside_word_end = coarse_anchors.caret_geometry({1, 3}, true);
    assert(inside_word && inside_word->bounds == Box({20, 40, 0, 20}) &&
           inside_word->scroll_region == 3);
    assert(inside_word_end && inside_word_end->bounds == Box({90, 40, 0, 20}));
    assert(coarse_anchors.caret_geometry({1, 11})); // valid boundary inside CJK cluster
    assert(!coarse_anchors.caret_geometry({1, 9})); // UTF-8 continuation
    assert(!coarse_anchors.caret_geometry({1, 16})); // unpainted source
    assert(!coarse_anchors.caret_geometry({1, 100}));
    const auto indexed_selection = interaction.selection_geometry({1, 1}, {2, 4});
    assert(indexed_selection.size() == 2);
    assert(indexed_selection[0].scroll_region == 0 &&
           indexed_selection[0].bounds == Box({10, 30, 10, 10}));
    assert(indexed_selection[1].scroll_region == 1 &&
           indexed_selection[1].bounds == Box({25, 30, 20, 10}));
    const auto clipped_selection = interaction.selection_geometry({1, 0}, {2, 4}, 25, 45);
    assert(clipped_selection.size() == 2);
    assert(interaction.selected_text({1, 1}, {2, 4}) == "b中c");
    assert(interaction.text_context({2, 3}) == "中c");
    assert(interaction.text_context({2, 1}).empty()); // Not a UTF-8 boundary.
    assert(interaction.text_context({2, 99}).empty());
    assert(interaction.text_context({999, 0}).empty());
    assert(interaction.text_context({2, 0}, 0).empty());
    Scene context_scene;
    std::string context_prefix;
    for (int n = 0; n < 90; ++n) context_prefix += "前文🙂";
    std::string context_suffix;
    for (int n = 0; n < 90; ++n) context_suffix += "后文🙂";
    context_scene.text_nodes = {{1, context_prefix + "书签位置" + context_suffix, 0, 0}};
    SceneTextIndex context_index(context_scene);
    const auto snippet = context_index.text_context({1, static_cast<std::uint32_t>(context_prefix.size())});
    assert(snippet.find("书签位置") != std::string::npos);
    assert(snippet.starts_with("…") && snippet.ends_with("…"));
    assert(snippet.find("�") == std::string::npos);
    assert(snippet.size() < 640); // Bounded transfer, not the whole text node.
    const auto ascii_search = interaction.find_text("B中");
    assert(ascii_search.size() == 1);
    assert((ascii_search[0] == TextRange{{1, 1}, {2, 3}}));
    const auto unicode_search = interaction.find_text("中c");
    assert(unicode_search.size() == 1);
    assert((unicode_search[0] == TextRange{{2, 0}, {2, 4}}));
    assert(interaction.find_text("missing").empty());
    const auto indexed_word = interaction.word_range({2, 0}, {2, 3});
    assert(indexed_word && *indexed_word == TextRange({{2, 0}, {2, 3}}));
    const auto indexed_selector = interaction.capture_selector({{1, 1}, {2, 4}});
    assert(indexed_selector && indexed_selector->exact == "b中c");
    const auto indexed_resolution = interaction.resolve_selector(*indexed_selector);
    assert(indexed_resolution && indexed_resolution->match == TextQuoteMatch::Hint &&
           indexed_resolution->range == TextRange({{1, 1}, {2, 4}}));

    SceneTextIndex rtl_index(rtl_scene);
    assert(rtl_index.hit_test(51, 15, 2)->anchor == TextAnchor({1, 4}));
    assert(rtl_index.hit_test(69, 15, 2)->anchor == TextAnchor({1, 0}));
    Scene rtl_ligature_scene = rtl_scene;
    auto rtl_ligature_shape = std::make_shared<ShapedText>(*rtl_shape);
    rtl_ligature_shape->runs[0].glyphs = {{1, 0, 4, 0, 0, 20, 0}};
    rtl_ligature_scene.commands[0].shaped_text = rtl_ligature_shape;
    SceneTextIndex rtl_ligature_index(rtl_ligature_scene);
    assert(rtl_ligature_index.caret_geometry({1, 2})->bounds.x == 70);
    assert(rtl_ligature_index.caret_geometry({1, 2}, true)->bounds.x == 50);

    Scene long_text_scene;
    long_text_scene.text_nodes.reserve(10000);
    long_text_scene.commands.reserve(10000);
    for (std::uint32_t id = 1; id <= 10000; ++id) {
        long_text_scene.text_nodes.push_back({id, "x", id - 1, id});
        long_text_scene.commands.push_back(coarse_text(
            id, 0, 1, {10, static_cast<float>(id - 1) * 20, 10, 12}, id % 7 == 0 ? 1U : 0U));
    }
    SceneTextIndex long_text_index(long_text_scene);
    assert(long_text_index.cluster_count() == 10000);
    assert(long_text_index.hit_test_candidate_count(100000, 24) <= 5);
    assert(long_text_index.hit_test_candidate_count(100000, 24, 1) <= 1);
    const auto long_hit = long_text_index.hit_test(12, 100000, 24);
    assert(long_hit && long_hit->anchor.node >= 4999 && long_hit->anchor.node <= 5002);

    // Links, media and fragment anchors share one non-text native index. A
    // point query is restricted to one vertical tile plus rare oversized
    // entries, and horizontal overflow ownership is exact rather than inferred
    // from whichever projected Android list happens to be resident.
    Scene interaction_scene;
    interaction_scene.anchors = {
        {"chapter", {0, 40, 320, 20}, false, ""},
        {"note", {20, 80, 120, 30}, true, "Footnote body"},
        {"chapter", {0, 400, 320, 20}, false, "duplicate must not win"},
    };
    interaction_scene.links.reserve(10002);
    for (std::size_t index = 0; index < 10000; ++index) {
        interaction_scene.links.push_back({
            "chapter-" + std::to_string(index) + ".xhtml",
            {10, static_cast<float>(index) * 20, 180, 12}, false,
            index % 7 == 0 ? 1U : 0U,
        });
    }
    interaction_scene.links.push_back({"note.xhtml#note", {12, 100000, 24, 12}, true, 1});
    interaction_scene.links.push_back({"whole.xhtml", {0, 0, 320, 200000}, false, 0});
    MediaRegion audio;
    audio.source = "voice.mp3";
    audio.media_type = "audio/mpeg";
    audio.bounds = {30, 120, 160, 40};
    audio.kind = MediaKind::Audio;
    audio.controls = true;
    audio.alternative_sources = {{"voice.ogg", "audio/ogg"}};
    interaction_scene.media_regions.push_back(audio);
    auto table_video = audio;
    table_video.source = "movie.mp4";
    table_video.media_type = "video/mp4";
    table_video.bounds = {400, 120, 240, 140};
    table_video.kind = MediaKind::Video;
    table_video.controls = false;
    table_video.autoplay = true;
    table_video.loop = true;
    table_video.muted = true;
    table_video.scroll_region = 2;
    table_video.alternative_sources = {{"movie.webm", "video/webm"}};
    interaction_scene.media_regions.push_back(table_video);

    SceneInteractionIndex region_index(interaction_scene);
    assert(region_index.link_count() == interaction_scene.links.size());
    assert(region_index.media_count() == 2);
    const auto chapter_anchor = region_index.element_anchor("chapter");
    const auto note_anchor = region_index.element_anchor("note");
    assert(chapter_anchor && chapter_anchor->bounds.y == 40);
    assert(note_anchor && note_anchor->footnote && note_anchor->footnote_text == "Footnote body");
    assert(!region_index.element_anchor("missing"));
    const auto nested_link = region_index.hit_test_link(15, 100005, 1);
    assert(nested_link && nested_link->href == "note.xhtml#note" && nested_link->footnote);
    const auto ordinary_link = region_index.hit_test_link(15, 100005, 0);
    assert(ordinary_link && ordinary_link->href == "chapter-5000.xhtml");
    assert(!region_index.hit_test_link(15, 100005, 9));
    assert(region_index.link_hit_candidate_count(100005) <= 16);
    assert(region_index.link_hit_candidate_count(100005, 1) <= 3);
    const auto audio_hit = region_index.hit_test_media(50, 140, 0);
    assert(audio_hit && audio_hit->source == "voice.mp3" && audio_hit->controls &&
           audio_hit->alternative_sources.size() == 1 &&
           audio_hit->alternative_sources[0].source == "voice.ogg" &&
           audio_hit->alternative_sources[0].media_type == "audio/ogg");
    const auto video_hit = region_index.hit_test_media(420, 140, 2);
    assert(video_hit && video_hit->kind == MediaKind::Video && video_hit->autoplay &&
           video_hit->loop && video_hit->muted && video_hit->scroll_region == 2);
    assert(!region_index.hit_test_media(420, 140, 0));
    assert(rejects([&] { (void)region_index.hit_test_link(
        std::numeric_limits<float>::quiet_NaN(), 10); }));

    ReplayPlatform replay;
    rebind_scene_fonts(restored, replay);
    assert(replay.faces.size() == 1 && replay.faces[0].family == "Guide Serif");
    assert(restored.fonts[0].id == 101);
    assert(replay.rebound_features == source.fonts[0].features);
    assert(restored.commands[0].font == 101);
    // Non-text commands can use the field for renderer-specific flags and are
    // deliberately not interpreted as a font handle.
    assert(restored.commands[1].font == 0);

    // A viewport projection preserves full-document geometry and balanced
    // paint state while omitting off-window glyphs and their semantic payload.
    Scene window_source = source;
    window_source.text_nodes.push_back({8, "later", 146, 151});
    window_source.links.push_back({"later.xhtml", {15, 900, 72, 20}, false});
    Command clip{};
    clip.kind = CommandKind::Clip;
    clip.box = {0, 0, 320, 500};
    Command opacity_begin{};
    opacity_begin.kind = CommandKind::OpacityBegin;
    opacity_begin.box = {0, 0, 320, 500};
    Command opacity_end = opacity_begin;
    opacity_end.kind = CommandKind::OpacityEnd;
    Command restore{};
    restore.kind = CommandKind::Restore;
    Command later = text;
    later.box.y = 900;
    later.text = "later";
    later.text_node = 8;
    later.source_begin = 0;
    later.source_end = 5;
    later.shaped_text.reset();
    window_source.commands = {clip, opacity_begin, text, opacity_end, restore, later};
    window_source.column_fragments = {
        {0, 0, 2, 3, {0, 0, 200, 640.25F}, 60},
        {2, 1, 5, 6, {0, 700.25F, 200, 500}, 230},
    };
    const auto first_window = project_scene_window(window_source, 0, 200);
    assert(first_window.width == window_source.width && first_window.height == window_source.height);
    assert(first_window.commands.size() == 5);
    assert(first_window.commands[0].kind == CommandKind::Clip);
    assert(first_window.commands[1].kind == CommandKind::OpacityBegin);
    assert(first_window.commands[2].kind == CommandKind::Text);
    assert(first_window.commands[3].kind == CommandKind::OpacityEnd);
    assert(first_window.commands[4].kind == CommandKind::Restore);
    assert(first_window.fonts.size() == 1 && first_window.fonts[0].id == 17);
    assert(first_window.text_nodes.size() == 1 && first_window.text_nodes[0].id == 7);
    assert(first_window.links.size() == 1 && first_window.links[0].bounds.y == 90);
    assert(first_window.anchors.size() == 1 &&
           first_window.anchors[0].id == window_source.anchors[0].id &&
           first_window.anchors[0].bounds.y == window_source.anchors[0].bounds.y);
    const auto later_window = project_scene_window(window_source, 850, 980);
    assert(later_window.commands.size() == 1 && later_window.commands[0].text_node == 8);
    assert(later_window.text_nodes.size() == 1 && later_window.text_nodes[0].id == 8);
    assert(later_window.links.size() == 1 && later_window.links[0].bounds.y == 900);
    assert(rejects([&] { (void)project_scene_window(window_source, 100, 100); }));
    {
        // Use half-open ink boundaries. State commands retained around the
        // first glyph do not belong to the range, even after a second crop.
        const auto cached = deserialize_scene(serialize_scene(window_source));
        const SceneWindowIndex windows(cached);
        const auto top = text.box.y, bottom = top + text.box.height;
        assert(windows.project(0, top).column_fragments.empty());
        assert(windows.project(bottom, later.box.y).column_fragments.empty());
        const auto exact = windows.project(top, bottom);
        assert(exact.commands.size() == 5 && exact.column_fragments.size() == 1);
        const auto edge = project_scene_window(exact, std::nextafter(bottom, top), bottom);
        const auto replay = deserialize_scene(serialize_scene(edge));
        assert(replay.column_fragments.size() == 1 && replay.column_fragments[0].command_begin == 2 &&
               replay.column_fragments[0].command_end == 3);
        const SceneTextIndex index(replay);
        assert(index.selected_text({7, 2}, {7, 6}) == "A中");
        const auto boxes = index.selection_geometry({7, 3}, {7, 6});
        assert(boxes.size() == 1 && boxes[0].bounds.y == top && boxes[0].scroll_region == 1);
        const auto tail = deserialize_scene(serialize_scene(later_window));
        assert(tail.column_fragments.size() == 1 && tail.column_fragments[0].page == 2 &&
               tail.column_fragments[0].column == 1 && tail.column_fragments[0].command_begin == 0 &&
               tail.column_fragments[0].command_end == 1);
        assert(SceneTextIndex(tail).selected_text({8, 0}, {8, 5}) == "later");
    }

    // A retained scrolling session indexes the chapter once. A small later
    // viewport must not inspect every command even though output order and the
    // complete-document coordinate space remain unchanged.
    Scene long_window_source;
    long_window_source.width = 320;
    long_window_source.height = 200000;
    long_window_source.fragmentation_breaks.push_back({0, FragmentationRule::Allow});
    for (std::uint32_t index = 0; index < 10000; ++index) {
        Command fill{};
        fill.kind = CommandKind::Fill;
        fill.box = {0, static_cast<float>(index * 20), 320, 12};
        long_window_source.commands.push_back(std::move(fill));
        long_window_source.fragmentation_breaks.push_back({float((index + 1) * 20), FragmentationRule::Force});
        long_window_source.column_fragments.push_back({index, 0, index, index + 1, {0, float(index * 20), 320, 20}, 12});
    }
    Command fixed{};
    fixed.kind = CommandKind::Fill;
    fixed.box = {0, 0, 320, 24};
    fixed.viewport_fixed = true;
    long_window_source.commands.push_back(std::move(fixed));
    SceneWindowIndex long_window_index(long_window_source);
    assert(long_window_index.inspected_command_count(100000, 100120) < 40);
    assert(long_window_index.candidate_command_count(100000, 100120) == 7);
    const auto indexed_window = long_window_index.project(100000, 100120);
    assert(indexed_window.commands.size() == 7);
    assert(indexed_window.commands.back().viewport_fixed);
    assert(indexed_window.column_fragments.size() == 6);
    for (std::size_t i = 0; i < indexed_window.column_fragments.size(); ++i) {
        const auto& f = indexed_window.column_fragments[i];
        assert(f.page == 5000 + i && f.command_begin == i && f.command_end == i + 1);
    }
    assert(indexed_window.commands.front().box.y == 100000);

    // Stroke shadows are portable paths with their own expanded ink bounds.
    // They must replay without font handles or extra selectable source ranges.
    {
        Scene strokes;
        strokes.width = 320; strokes.height = 200;
        strokes.fragmentation_breaks = {
            {0, FragmentationRule::Allow},
            {strokes.height, FragmentationRule::Allow},
        };
        Command shadow{};
        shadow.kind = CommandKind::TextDecorationShadow;
        shadow.box = {10, 10, 80, 24}; shadow.color = 0x80ff0000;
        shadow.path = {0, 20, 22, 1, 80, 22};
        shadow.stroke_width = 3; shadow.blur_radius = 6;
        shadow.dashes = {0, 6}; shadow.round_caps = true;
        shadow.shadow_layer = 2; // Only completed paint order is on the wire.
        strokes.commands.push_back(shadow);
        const auto copy = deserialize_scene(serialize_scene(strokes));
        const auto& actual = copy.commands.at(0);
        assert(actual.kind == shadow.kind && actual.path == shadow.path);
        assert(actual.color == shadow.color && actual.dashes == shadow.dashes);
        assert(actual.blur_radius == 6 && actual.stroke_width == 3 && actual.round_caps);
        assert(actual.box.y == 10 && actual.box.height == 24);
        assert(actual.shadow_layer == 0 && actual.text_node == 0 && !actual.shaped_text);
        assert(project_scene_window(copy, 0, 35).commands.size() == 1);
        assert(project_scene_window(copy, 40, 100).commands.empty());
        ReplayPlatform platform;
        auto rebound = copy;
        rebind_scene_fonts(rebound, platform);
        assert(platform.next_id == 100 && rebound.commands[0].font == 0);
        strokes.commands[0].blur_radius = 257;
        assert(rejects([&] { (void)serialize_scene(strokes); }));
        strokes.commands[0].blur_radius = 6;
        strokes.commands[0].stroke_width = 0;
        assert(rejects([&] { (void)serialize_scene(strokes); }));
        strokes.commands[0].stroke_width = 3;
        strokes.commands[0].text_node = 7;
        assert(rejects([&] { (void)serialize_scene(strokes); }));
    }

    auto corrupt = bytes;
    auto old_version = bytes;
    for (const auto version : {5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 31, 32, 33, 34, 35}) {
        old_version[8] = version;
        assert(rejects([&] { (void)deserialize_scene(old_version); }));
    }
    corrupt.back() ^= 0x40;
    assert(rejects([&] { (void)deserialize_scene(corrupt); }));
    assert(rejects([&] { (void)deserialize_scene(
        std::span<const std::uint8_t>(bytes.data(), bytes.size() - 1)); }));
    auto wrong_version = bytes;
    wrong_version[8] ^= 1;
    assert(rejects([&] { (void)deserialize_scene(wrong_version); }));

    using Rule = FragmentationRule;
    using Boundary = FragmentationBoundary;
    for (const auto& invalid_breaks : std::vector<std::vector<Boundary>>{
            {}, {{0, Rule::Allow}},
            {{1, Rule::Allow}, {source.height, Rule::Allow}},
            {{0, Rule::Allow}, {640.25F, Rule::Allow}, {640.25F, Rule::Avoid},
             {source.height, Rule::Allow}},
            {{0, Rule::Allow}, {700, Rule::Allow}, {600, Rule::Allow},
             {source.height, Rule::Allow}},
            {{0, Rule::Allow}, {source.height - 1, Rule::Allow}},
            {{0, Rule::Allow}, {std::numeric_limits<float>::quiet_NaN(), Rule::Allow},
             {source.height, Rule::Allow}},
            {{0, Rule::Allow}, {640.25F, static_cast<Rule>(255)},
             {source.height, Rule::Allow}}}) {
        auto invalid_scene = source;
        invalid_scene.fragmentation_breaks = invalid_breaks;
        assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
    }
	{
		auto invalid_scene = source;
		invalid_scene.fragmentation_breaks[1].page_side = FragmentationPageSide::Left;
		assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
		invalid_scene = source;
		invalid_scene.fragmentation_breaks.back().page_side =
			static_cast<FragmentationPageSide>(255);
		assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
	}

    // Batching scalar appends must retain finite-value checks before encoding,
    // including values nested in glyphs rather than just scene dimensions.
    for (const auto invalid : {std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::quiet_NaN()}) {
        auto invalid_scene = source;
        invalid_scene.width = invalid;
        assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
        invalid_scene = source;
        invalid_scene.commands[0].text_offset_x = invalid;
        assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
        invalid_scene = source;
        invalid_scene.commands[0].text_baseline = invalid;
        assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
        invalid_scene = source;
        auto invalid_shape = std::make_shared<ShapedText>(*shaped);
        invalid_shape->runs[0].glyphs[0].x_advance = invalid;
        invalid_scene.commands[0].shaped_text = invalid_shape;
        assert(rejects([&] { (void)serialize_scene(invalid_scene); }));
    }
    {
        auto oversized_scene = source;
        oversized_scene.warnings = {std::string(16U * 1024U * 1024U + 1, 'x')};
        bool rejected = false;
        try { (void)serialize_scene(oversized_scene); }
        catch (const std::length_error&) { rejected = true; }
        assert(rejected);
    }

    std::cout << "BookCore HTML scene cache round-trip passed: " << bytes.size() << " bytes\n";
    // Optional diagnostic, never a timing assertion or part of conformance.
    // Repeats rich commands to isolate writer overhead from parsing/shaping.
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark") {
        auto large = source;
        large.commands.clear();
        large.commands.reserve(18000);
        for (int i = 0; i < 9000; ++i) {
            large.commands.push_back(text);
            large.commands.push_back(shape);
        }
        double elapsed = 0;
        std::size_t cache_bytes = 0;
        for (int i = 0; i < 3; ++i) {
            const auto started = std::chrono::steady_clock::now();
            const auto encoded = serialize_scene(large);
            elapsed += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started).count();
            cache_bytes = encoded.size();
        }
        std::cout << "Cache writer diagnostic: commands=" << large.commands.size()
                  << " bytes=" << cache_bytes << " meanSerializeMs=" << elapsed / 3 << '\n';
    }
    return 0;
}
