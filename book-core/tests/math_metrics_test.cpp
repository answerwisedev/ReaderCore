#if defined(NDEBUG)
#error "OpenType math metrics tests require assertions"
#endif
#include "book/core/text_engine.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace bookcore::text;

FontFace load(const TextEngine& engine, const char* path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    return engine.load_font(bytes);
}

template<class Exception, class F> void rejects(F run) {
    try { run(); }
    catch (const Exception&) { return; }
    assert(false);
}

std::uint32_t glyph(const FontFace& face, std::string_view text, float size) {
    ShapeRequest request;
    request.utf8 = text;
    request.font_size = size;
    const auto run = face.shape(request);
    assert(run.glyphs.size() == 1 && run.glyphs.front().id);
    const auto id = run.glyphs.front().id;
    assert(run.x_advance == face.glyph_advance(id, size));
    return id;
}

// Reference values come from the pinned Noto Sans Math 3.000 MATH and
// hmtx tables (1000 design units per em). Allow one 26.6 rounding unit.
void measure(const FontFace& face, float size) {
    const auto check = [size](float value, float units) {
        assert(std::abs(value - size * units / 1000.f) <= 1.f / 64);
    };
    const auto m = face.math_metrics(size);
    assert(m && m->script_percent_scale_down == 60 && m->script_script_percent_scale_down == 50);
    assert(m->radical_degree_bottom_raise_percent == 56);
    check(m->delimited_sub_formula_min_height, 2300);
    check(m->display_operator_min_height, 2300);
    check(m->math_leading, 150);
    check(m->axis_height, 278);
    check(m->accent_base_height, 556);
    check(m->flattened_accent_base_height, 714);
    check(m->subscript_shift_down, 210);
    check(m->subscript_top_max, 430);
    check(m->subscript_baseline_drop_min, 140);
    check(m->superscript_shift_up, 390);
    check(m->superscript_shift_up_cramped, 280);
    check(m->superscript_bottom_min, 134);
    check(m->superscript_baseline_drop_max, 240);
    check(m->sub_superscript_gap_min, 160);
    check(m->superscript_bottom_max_with_subscript, 430);
    check(m->space_after_script, 40);
    check(m->upper_limit_gap_min, 100);
    check(m->upper_limit_baseline_rise_min, 244);
    check(m->lower_limit_gap_min, 100);
    check(m->lower_limit_baseline_drop_min, 630);
    check(m->stack_top_shift_up, 529);
    check(m->stack_top_display_style_shift_up, 704);
    check(m->stack_bottom_shift_down, 320);
    check(m->stack_bottom_display_style_shift_down, 673);
    check(m->stack_gap_min, 178);
    check(m->stack_display_style_gap_min, 336);
    check(m->stretch_stack_top_shift_up, 244);
    check(m->stretch_stack_bottom_shift_down, 559);
    check(m->stretch_stack_gap_above_min, 100);
    check(m->stretch_stack_gap_below_min, 100);
    check(m->fraction_numerator_shift_up, 529);
    check(m->fraction_numerator_display_style_shift_up, 704);
    check(m->fraction_denominator_shift_down, 320);
    check(m->fraction_denominator_display_style_shift_down, 673);
    check(m->fraction_numerator_gap_min, 71);
    check(m->fraction_num_display_style_gap_min, 150);
    check(m->fraction_rule_thickness, 71);
    check(m->fraction_denominator_gap_min, 71);
    check(m->fraction_denom_display_style_gap_min, 150);
    check(m->skewed_fraction_horizontal_gap, 350);
    check(m->skewed_fraction_vertical_gap, 71);
    check(m->overbar_vertical_gap, 150);
    check(m->overbar_rule_thickness, 71);
    check(m->overbar_extra_ascender, 71);
    check(m->underbar_vertical_gap, 150);
    check(m->underbar_rule_thickness, 71);
    check(m->underbar_extra_descender, 71);
    check(m->radical_vertical_gap, 89);
    check(m->radical_display_style_vertical_gap, 190);
    check(m->radical_rule_thickness, 71);
    check(m->radical_extra_ascender, 71);
    check(m->radical_kern_before_degree, 51);
    check(m->radical_kern_after_degree, -450);

    const auto root = glyph(face, "√", size);
    const auto stretch = face.math_stretch(root, size);
    assert(stretch.variants.size() == 6 && stretch.variants.front().glyph_id == root);
    assert(std::is_sorted(stretch.variants.begin(), stretch.variants.end(),
        [](const auto& a, const auto& b) { return a.advance < b.advance; }));
    check(stretch.variants.front().advance, 1057);
    check(stretch.variants.back().advance, 2867);
    check(face.glyph_advance(stretch.variants[1].glyph_id, size), 746);
    assert(stretch.parts.size() == 3);
    const auto& first = stretch.parts.front();
    const auto& middle = stretch.parts[1];
    const auto& last = stretch.parts.back();
    assert(!first.extender && middle.extender && !last.extender);
    assert(first.start_connector == 0 && last.end_connector == 0);
    check(first.end_connector, 1333);
    check(first.full_advance, 1538);
    check(middle.full_advance, 1070);
    check(last.start_connector, 998);
    check(last.full_advance, 1069);
    check(stretch.min_overlap, 100);
    for (const auto& part : stretch.parts) {
        check(face.glyph_advance(part.glyph_id, size), 866);
        assert(face.ink_bounds(part.glyph_id, size));
    }

    const auto integral = glyph(face, "∫", size);
    check(face.math_italic_correction(integral, size), 274);
    check(face.math_stretch(integral, size).italic_correction, 90);
    const auto parenthesis = face.math_stretch(glyph(face, "(", size), size);
    assert(parenthesis.variants.size() == 13 && parenthesis.parts.size() == 3);
    check(parenthesis.variants.back().advance, 3768);
    check(face.glyph_advance(parenthesis.variants.back().glyph_id, size), 722);
    const auto sum = face.math_stretch(glyph(face, "∑", size), size);
    assert(sum.variants.size() == 2 && sum.parts.empty());

    // Horizontal constructions with no prebuilt variants remain usable.
    const auto arrow = glyph(face, "→", size);
    const auto across = face.math_stretch(arrow, size, MathAxis::Horizontal);
    assert(across.variants.empty() && across.parts.size() == 2 && across.parts.front().extender);
    check(across.parts.back().start_connector, 500);
    check(across.parts.back().full_advance, 910);
    check(across.min_overlap, 100);
    assert(face.math_stretch(arrow, size).parts.empty());
    const auto brace = face.math_stretch(glyph(face, "⏞", size), size, MathAxis::Horizontal);
    assert(brace.variants.size() == 6 && brace.parts.size() == 5);
    check(brace.variants.back().advance, 4000);
    assert(brace.parts[1].extender && !brace.parts[2].extender && brace.parts[3].extender);
}

void fallback(const FontFace& plain) {
    const auto id = glyph(plain, "(", 24);
    assert(!plain.math_metrics(24));
    const auto empty = plain.math_stretch(id, 24);
    assert(empty.parts.empty() && empty.variants.empty() && !empty.min_overlap && !empty.italic_correction);
    assert(plain.math_italic_correction(id, 24) == 0);
    assert(plain.glyph_advance(id, 24) > 0 && plain.metrics(24).ascent > 0);
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    TextEngine engine;
    const auto math = load(engine, argv[1]);
    fallback(load(engine, argv[2]));
    measure(math, 1000);
    measure(math, 19.25f);

    constexpr auto bad_id = std::numeric_limits<std::uint32_t>::max();
    assert(math.math_stretch(bad_id, 20).variants.empty());
    assert(math.glyph_advance(bad_id, 20) == 0 && math.math_italic_correction(bad_id, 20) == 0);
    rejects<std::logic_error>([] { (void)FontFace{}.math_metrics(20); });
    rejects<std::invalid_argument>([&] { (void)math.math_stretch(1, 20, static_cast<MathAxis>(7)); });
    for (float size : {0.f, -2.f, std::numeric_limits<float>::quiet_NaN(),
                       std::numeric_limits<float>::infinity()}) {
        rejects<std::invalid_argument>([&] { (void)math.math_metrics(size); });
        rejects<std::invalid_argument>([&] { (void)math.math_stretch(1, size); });
        rejects<std::invalid_argument>([&] { (void)math.math_italic_correction(1, size); });
        rejects<std::invalid_argument>([&] { (void)math.glyph_advance(1, size); });
    }

    // All workers share the same mutable FreeType face and HarfBuzz font.
    std::vector<std::thread> workers;
    for (float size : {11.f, 17.25f, 32.f, 64.5f}) {
        workers.emplace_back([math, size] {
            for (int repeat = 0; repeat < 16; ++repeat) measure(math, size);
        });
    }
    for (auto& worker : workers) worker.join();
}
