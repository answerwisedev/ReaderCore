#pragma once

#include <cstdint>
#include <vector>

namespace bookcore::text {

// The 56 OpenType MathConstants, retaining the names and signs of the
// specification. Distances are CSS pixels at the requested font size.
// Positive shifts are in the named direction, axis_height is above the
// baseline, and kern values may be negative. Percentages are unscaled
// (80 means 80%). No synthetic defaults are substituted.
struct MathMetrics {
    float script_percent_scale_down = 0;
    float script_script_percent_scale_down = 0;
    float delimited_sub_formula_min_height = 0;
    float display_operator_min_height = 0;
    float math_leading = 0;
    float axis_height = 0;
    float accent_base_height = 0;
    float flattened_accent_base_height = 0;

    float subscript_shift_down = 0;
    float subscript_top_max = 0;
    float subscript_baseline_drop_min = 0;
    float superscript_shift_up = 0;
    float superscript_shift_up_cramped = 0;
    float superscript_bottom_min = 0;
    float superscript_baseline_drop_max = 0;
    float sub_superscript_gap_min = 0;
    float superscript_bottom_max_with_subscript = 0;
    float space_after_script = 0;

    float upper_limit_gap_min = 0;
    float upper_limit_baseline_rise_min = 0;
    float lower_limit_gap_min = 0;
    float lower_limit_baseline_drop_min = 0;

    float stack_top_shift_up = 0;
    float stack_top_display_style_shift_up = 0;
    float stack_bottom_shift_down = 0;
    float stack_bottom_display_style_shift_down = 0;
    float stack_gap_min = 0;
    float stack_display_style_gap_min = 0;
    float stretch_stack_top_shift_up = 0;
    float stretch_stack_bottom_shift_down = 0;
    float stretch_stack_gap_above_min = 0;
    float stretch_stack_gap_below_min = 0;

    float fraction_numerator_shift_up = 0;
    float fraction_numerator_display_style_shift_up = 0;
    float fraction_denominator_shift_down = 0;
    float fraction_denominator_display_style_shift_down = 0;
    float fraction_numerator_gap_min = 0;
    float fraction_num_display_style_gap_min = 0;
    float fraction_rule_thickness = 0;
    float fraction_denominator_gap_min = 0;
    float fraction_denom_display_style_gap_min = 0;
    float skewed_fraction_horizontal_gap = 0;
    float skewed_fraction_vertical_gap = 0;

    float overbar_vertical_gap = 0;
    float overbar_rule_thickness = 0;
    float overbar_extra_ascender = 0;
    float underbar_vertical_gap = 0;
    float underbar_rule_thickness = 0;
    float underbar_extra_descender = 0;

    float radical_vertical_gap = 0;
    float radical_display_style_vertical_gap = 0;
    float radical_rule_thickness = 0;
    float radical_extra_ascender = 0;
    float radical_kern_before_degree = 0;
    float radical_kern_after_degree = 0;
    float radical_degree_bottom_raise_percent = 0;
};

enum class MathAxis { Vertical, Horizontal };

struct MathVariant {
    std::uint32_t glyph_id = 0;
    float advance = 0;
};

struct MathPart {
    std::uint32_t glyph_id = 0;
    float start_connector = 0;
    float end_connector = 0;
    float full_advance = 0;
    bool extender = false;
};

// Variants and parts follow the font's construction order. Vertical parts
// start at the bottom and horizontal parts at the left. All dimensions
// here describe the stretching axis in CSS pixels. The italic correction
// belongs to the assembled glyph, independent of the nominal glyph.
struct MathStretch {
    std::vector<MathVariant> variants;
    std::vector<MathPart> parts;
    float min_overlap = 0;
    float italic_correction = 0;
};

} // namespace bookcore::text
