#pragma once

#include "html_page_model.h"

namespace bookcore::html::typeset {

// One measurement covers one physical page. Empty tracks have zero
// occupation. Occupation includes inline decorations, floats and notes.
struct ColumnPage {
    std::vector<float> used;
    float smallest_line = 0;
    bool terminal = false;
    void line(float height) {
        if (height > 0 && (!smallest_line || height < smallest_line)) smallest_line = height;
    }
};

// A shortened column could not accept its first indivisible object. This
// signals an infeasible candidate, never an error in the original document.
struct ShortColumn {};

using ColumnLimits = std::vector<float>;
using ColumnTrial = std::function<std::optional<ColumnPage>(const ColumnLimits&)>;

// The caller owns the prefix and validates the final source position of
// each trial. Leave the chosen page in place. No trial may publish a page.
void balance_columns(const Axes& axes, const ColumnPage& natural, const ColumnTrial& trial);

} // namespace bookcore::html::typeset
