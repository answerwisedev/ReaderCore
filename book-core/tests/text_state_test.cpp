#if defined(NDEBUG)
#error "BookCore text-state tests require active assertions in optimized builds"
#endif

#include "book/core/text_engine.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace bookcore::text;

namespace {

std::shared_ptr<const std::vector<std::uint8_t>> read_font(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Missing text-state font fixture: " + path);
    const auto length = input.tellg();
    if (length <= 0 || length > 256 * 1024 * 1024)
        throw std::runtime_error("Invalid text-state font fixture size");
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes->data()), static_cast<std::streamsize>(length)))
        throw std::runtime_error("Incomplete text-state font fixture");
    return bytes;
}

void equal(const GlyphRun& actual, const GlyphRun& expected) {
    assert(actual.direction == expected.direction && actual.source_size == expected.source_size);
    assert(actual.x_advance == expected.x_advance && actual.y_advance == expected.y_advance);
    assert(actual.glyphs.size() == expected.glyphs.size());
    for (std::size_t index = 0; index < actual.glyphs.size(); ++index) {
        const auto& a = actual.glyphs[index];
        const auto& b = expected.glyphs[index];
        assert(a.id == b.id && a.source_begin == b.source_begin && a.source_end == b.source_end);
        assert(a.x_advance == b.x_advance && a.y_advance == b.y_advance);
        assert(a.x_offset == b.x_offset && a.y_offset == b.y_offset);
    }
}

void equal(const FontMetrics& a, const FontMetrics& b) {
    assert(a.ascent == b.ascent && a.descent == b.descent && a.line_height == b.line_height);
    assert(a.underline_position == b.underline_position && a.underline_thickness == b.underline_thickness);
    assert(a.em_ascent == b.em_ascent && a.em_descent == b.em_descent &&
           a.x_height == b.x_height);
}

void verify_unicode_coverage(const std::string& directory) {
    TextEngine engine;
    const auto original = engine.load_font(read_font(directory + "/Roboto-Regular.ttf"));
    const bookcore::UnicodeRange only_i[] = {{U'i', U'i'}};
    const bookcore::UnicodeRange only_w[] = {{U'W', U'W'}};
    const auto i = original.with_unicode_ranges(only_i), w = original.with_unicode_ranges(only_w);
    assert(i.has_glyph(U'i') && !i.has_glyph(U'W') && w.has_glyph(U'W') && !w.has_glyph(U'i'));
    assert(original.has_glyph(U'i') && original.has_glyph(U'W'));
    const std::vector<FontFace> partial{i, w};
    assert(uncovered_clusters(partial, "iWA") == "A");
    assert(uncovered_clusters(std::span<const FontFace>(&i, 1), "e\u0301") == "e\u0301");
    const std::vector<FontFace> cascade{i, w, original};
    ShapeRequest request;
    request.utf8 = "iiWWAA"; request.direction = Direction::LeftToRight;
    const auto result = shape_with_fallback(cascade, request);
    assert(result.runs.size() == 3 && result.runs[0].font_index == 0 && result.runs[1].font_index == 1 && result.runs[2].font_index == 2);
    // The coverage fast path must retain the strict UTF-8 contract while it
    // reuses decoded scalar storage across clusters and candidate faces.
    const std::string invalid_utf8{"\xC0\xAF", 2}; // Overlong '/'.
    const auto rejects_invalid_utf8 = [&](auto&& operation) {
        bool invalid_rejected = false;
        try { operation(); }
        catch (const std::invalid_argument&) { invalid_rejected = true; }
        assert(invalid_rejected);
    };
    rejects_invalid_utf8([&] { (void)i.supports_cluster(invalid_utf8); });
    rejects_invalid_utf8([&] { (void)uncovered_clusters(cascade, invalid_utf8); });
    request.utf8 = invalid_utf8;
    rejects_invalid_utf8([&] { (void)shape_with_fallback(cascade, request); });
    equal(i.metrics(32), original.metrics(32));
    equal(i.shape(request), original.shape(request)); // Coverage restricts selection, not glyph ink or shared FT state.
    bool rejected = false;
    try { (void)original.with_unicode_ranges(std::vector<bookcore::UnicodeRange>{{0x80, 0x7f}}); }
    catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
}

void verify_ink_transform(const std::string& directory) {
    TextEngine engine;
    const auto face = engine.load_font(read_font(directory + "/Roboto-Regular.ttf"));
    const auto alias = face;
    ShapeRequest request;
    request.utf8 = "M"; request.font_size = 48.f; request.direction = Direction::LeftToRight;
    const auto normal = face.shape(request);
    const auto id = normal.glyphs.front().id;
    const auto original = face.ink_intervals(id, 48.f, -24.f, -20.f);
    const auto bold = face.ink_intervals(id, 48.f, -24.f, -20.f, {.embolden_em = 1.f / 34.f});
    const auto italic = face.ink_intervals(id, 48.f, -24.f, -20.f, {.skew_x = -.25f});
    assert(!original.empty() && !bold.empty() && !italic.empty());
    const auto extent = [](const auto& intervals) {
        float left = std::numeric_limits<float>::max(), right = -left;
        for (const auto& interval : intervals) { left = std::min(left, interval.left); right = std::max(right, interval.right); }
        return std::pair{left, right};
    };
    const auto [left, right] = extent(original);
    const auto [bold_left, bold_right] = extent(bold);
    const auto [italic_left, italic_right] = extent(italic);
    assert(bold_right - bold_left > right - left);
    assert(italic_left > left + 3.f && italic_right > right + 3.f);
    const auto combined = face.ink_intervals(id, 48.f, -24.f, -20.f, {1.f / 34.f, -.25f});
    assert(!combined.empty());
    const auto original_bounds = face.ink_bounds(id, 48.f);
    const auto bold_bounds = face.ink_bounds(id, 48.f, {.embolden_em = 1.f / 34.f});
    const auto italic_bounds = face.ink_bounds(id, 48.f, {.skew_x = -.25f});
    assert(original_bounds && bold_bounds && italic_bounds);
    assert(bold_bounds->right - bold_bounds->left > original_bounds->right - original_bounds->left);
    assert(bold_bounds->bottom - bold_bounds->top > original_bounds->bottom - original_bounds->top);
    // A shear pivots around the baseline: the lower-left contour may stay in
    // place while the negative-y cap moves right. The union must extend right,
    // not translate both extrema like the narrow horizontal band above.
    assert(italic_bounds->right > original_bounds->right + 3.f);
    assert(italic_bounds->left != original_bounds->left ||
           italic_bounds->right != original_bounds->right);
    // Every query reloads its glyph: no accumulated embolden/shear, no shared
    // face transform or advance mutation for the next layout consumer.
    const auto again = alias.ink_intervals(id, 48.f, -24.f, -20.f);
    assert(again.size() == original.size());
    for (std::size_t i = 0; i < original.size(); ++i)
        assert(again[i].left == original[i].left && again[i].right == original[i].right);
    const auto again_bounds = alias.ink_bounds(id, 48.f);
    assert(again_bounds && again_bounds->left == original_bounds->left &&
           again_bounds->top == original_bounds->top &&
           again_bounds->right == original_bounds->right &&
           again_bounds->bottom == original_bounds->bottom);
    equal(alias.shape(request), normal);
    for (const InkTransform invalid : {InkTransform{-1.f, 0.f}, InkTransform{2.f, 0.f},
         InkTransform{0.f, 17.f}, InkTransform{std::numeric_limits<float>::quiet_NaN(), 0.f},
         InkTransform{0.f, std::numeric_limits<float>::infinity()}}) {
        bool rejected = false;
        try { (void)face.ink_intervals(id, 48.f, -24.f, -20.f, invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
        rejected = false;
        try { (void)face.ink_bounds(id, 48.f, invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
    }
    std::cout << "Backend outline ink transforms preserve shaping and shared face state\n";
}

void verify(const std::string& directory, const char* file, const char* text,
            Direction direction, const char* language,
            std::span<const Variation> variations = {}) {
    const auto bytes = read_font(directory + '/' + file);
    TextEngine engine;
    const auto reused = engine.load_font(bytes, 0, variations);
    // Copying a face shares its mutable state and lock; two consumers changing
    // sizes must not acquire independent, stale cached-size assumptions.
    const auto alias = reused;
    ShapeRequest request;
    request.utf8 = text;
    request.direction = direction;
    request.language = language;
    for (const float size : {32.f, 32.f, 12.f, 32.f, 32.003f, 36.25f, 32.f}) {
        request.font_size = size;
        const auto fresh = engine.load_font(bytes, 0, variations);
        const auto expected_metrics = fresh.metrics(size);
        assert(std::abs(expected_metrics.em_ascent + expected_metrics.em_descent - size) < .001f);
        assert(expected_metrics.em_ascent > 0 && expected_metrics.em_descent >= 0 &&
               expected_metrics.x_height > 0);
        const auto expected = fresh.shape(request);
        assert(!expected.glyphs.empty());
        equal(reused.metrics(size), expected_metrics);
        equal(reused.shape(request), expected);
        equal(reused.shape(request), expected);
        (void)alias.metrics(17.f);
        equal(reused.shape(request), expected);
        equal(reused.metrics(size), expected_metrics);

        const auto id = expected.glyphs.front().id;
        const auto expected_ink = fresh.ink_intervals(id, size, -1.f, 1.f);
        const auto actual_ink = reused.ink_intervals(id, size, -1.f, 1.f);
        assert(actual_ink.size() == expected_ink.size());
        for (std::size_t i = 0; i < actual_ink.size(); ++i)
            assert(actual_ink[i].left == expected_ink[i].left && actual_ink[i].right == expected_ink[i].right);
        // Outline loading and OpenType feature changes must not stale shaping.
        request.features = {{0x6b65726eU, 0, 0, UINT32_MAX}, {0x6c696761U, 0, 0, UINT32_MAX}};
        equal(reused.shape(request), fresh.shape(request));
        request.features.clear();
        equal(reused.shape(request), expected);
        request.direction = direction == Direction::TopToBottom
            ? Direction::LeftToRight : Direction::TopToBottom;
        equal(reused.shape(request), fresh.shape(request));
        request.direction = direction;
        equal(reused.shape(request), expected);
    }
    // Validation must run even when the last valid size is reusable.
    for (const float invalid : {0.f, -1.f, 65537.f,
                               std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::quiet_NaN()}) {
        bool rejected = false;
        try { (void)reused.metrics(invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
    }
    request.font_size = 32.f;
    const auto fresh = engine.load_font(bytes, 0, variations);
    equal(reused.shape(request), fresh.shape(request));
    std::cout << "Text-state font passed: " << file << " direction=" << static_cast<int>(direction)
              << " axes=" << variations.size() << '\n';
}

void benchmark(const std::string& directory) {
    const auto bytes = read_font(directory + "/NotoSansCJK-Regular.ttc");
    TextEngine engine;
    const auto face = engine.load_font(bytes);
    ShapeRequest request;
    request.utf8 = "\u5929\u5730\u7384\u9ec4\u5b87\u5b99\u6d2a\u8352\u3002\u6f22\u5b57\u3068\u3072\u3089\u304c\u306a\u30ab\u30bf\u30ab\u30ca";
    request.font_size = 32.f;
    request.direction = Direction::LeftToRight;
    request.language = "ja";
    double elapsed = 0;
    std::size_t glyphs = 0;
    for (int pass = 0; pass < 3; ++pass) {
        const auto started = std::chrono::steady_clock::now();
        for (int i = 0; i < 1500; ++i) {
            (void)face.metrics(request.font_size);
            glyphs += face.shape(request).glyphs.size();
        }
        elapsed += std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count();
    }
    std::cout << "Text-state diagnostic: callsPerPass=1500 meanMetricsShapeMs="
              << elapsed / 3 << " glyphs=" << glyphs << '\n';
}

void verify_variable_width(const std::string& directory) {
    // Shared-vs-fresh equality alone can pass when both ignore every axis.
    // Compare a real wdth instance to an independently configured FT face.
    for (const auto* file : {"Roboto-Regular.ttf", "RobotoFlex-Regular.ttf"}) {
        if (!std::ifstream(directory + '/' + file).good()) continue;
        const auto bytes = read_font(directory + '/' + file);
        FT_Library library = nullptr;
        FT_Face oracle = nullptr;
        assert(FT_Init_FreeType(&library) == 0);
        assert(FT_New_Memory_Face(library, bytes->data(), bytes->size(), 0, &oracle) == 0);
        FT_MM_Var* description = nullptr;
        if (FT_Get_MM_Var(oracle, &description) != 0) {
            FT_Done_Face(oracle); FT_Done_FreeType(library);
            continue;
        }
        std::vector<FT_Fixed> coordinates;
        std::optional<std::size_t> width_axis;
        for (FT_UInt i = 0; i < description->num_axis; ++i) {
            coordinates.push_back(description->axis[i].def);
            if (description->axis[i].tag == 0x77647468U &&
                description->axis[i].minimum < description->axis[i].def) width_axis = i;
        }
        if (!width_axis) {
            FT_Done_MM_Var(library, description);
            FT_Done_Face(oracle); FT_Done_FreeType(library);
            continue;
        }
        const auto axis = *width_axis;
        coordinates[axis] = description->axis[axis].minimum;
        const Variation variation{0x77647468U, coordinates[axis] / 65536.f};
        assert(FT_Set_Var_Design_Coordinates(oracle, coordinates.size(), coordinates.data()) == 0);
        FT_Done_MM_Var(library, description);
        TextEngine engine;
        const auto narrow = engine.load_font(bytes, 0, std::span(&variation, 1));
        const auto alias = narrow;
        const auto normal = engine.load_font(bytes);
        ShapeRequest request;
        request.utf8 = "iiiiWWWW";
        request.direction = Direction::LeftToRight;
        request.language = "en";
        request.features = {{0x6b65726eU, 0, 0, UINT32_MAX}, {0x6c696761U, 0, 0, UINT32_MAX}};
        for (const float size : {32.f, 32.f, 12.f, 48.f, 32.f}) {
            assert(FT_Set_Char_Size(oracle, 0, static_cast<FT_F26Dot6>(size * 64), 72, 72) == 0);
            float advance = 0;
            for (const char character : request.utf8) {
                const auto glyph = FT_Get_Char_Index(oracle, character);
                assert(glyph != 0 && FT_Load_Glyph(oracle, glyph, FT_LOAD_NO_HINTING) == 0);
                advance += oracle->glyph->advance.x / 64.f;
            }
            request.font_size = size;
            const auto actual = narrow.shape(request);
            assert(actual.x_advance == advance);
            assert(actual.x_advance < normal.shape(request).x_advance);
            (void)alias.metrics(17.f);
            assert(narrow.shape(request).x_advance == advance);
        }
        FT_Done_Face(oracle); FT_Done_FreeType(library);
        std::cout << "Variable width matches independent FreeType: " << file
                  << " wdth=" << variation.value << '\n';
        return;
    }
    std::cout << "Variable-width fixture unavailable; independent axis check not executed\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::string_view(argv[2]) != "--benchmark")) {
        std::cerr << "Usage: book_core_text_state_test <font-fixture-directory> [--benchmark]\n";
        return 2;
    }
    try {
        const std::string directory = argv[1];
        verify_unicode_coverage(directory);
        verify_ink_transform(directory);
        verify(directory, "Roboto-Regular.ttf", "office AV A\u00e9\u03a9", Direction::LeftToRight, "en");
        verify(directory, "NotoSansCJK-Regular.ttc", "\u6f22\u5b57\u3068\u30ab\u30ca", Direction::LeftToRight, "ja");
        verify(directory, "NotoSansCJK-Regular.ttc", "\u6f22\u5b57\u3068\u30ab\u30ca", Direction::TopToBottom, "ja");
        verify(directory, "NotoNaskhArabic-Regular.ttf", "\u0633\u0644\u0627\u0645", Direction::RightToLeft, "ar");
        verify(directory, "NotoColorEmoji.ttf", "\U0001f469\u200d\U0001f4bb\u2665\ufe0f", Direction::LeftToRight, "en");
        // A variable-font fixture is optional, but its absence is reported, not
        // counted as evidence that variation behavior has been tested.
        if (std::ifstream(directory + "/RobotoFlex-Regular.ttf").good()) {
            const Variation axes[] = {{0x77676874U, 650.f}, {0x77647468U, 90.f}};
            verify(directory, "RobotoFlex-Regular.ttf", "office AV", Direction::LeftToRight, "en", axes);
        } else if (std::ifstream(directory + "/NotoSansDevanagari-VF.ttf").good()) {
            const Variation axes[] = {{0x77676874U, 650.f}};
            verify(directory, "NotoSansDevanagari-VF.ttf", "\u0915\u0930\u094d\u092e", Direction::LeftToRight, "hi", axes);
        } else std::cout << "Variable-font fixture unavailable; variation check not executed\n";
        verify_variable_width(directory);
        if (argc == 3) benchmark(directory);
        std::cout << "BookCore text-state reuse, size changes, outlines and validation passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
