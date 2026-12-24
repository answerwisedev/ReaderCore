#include "html_page_columns.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace bookcore::html::typeset {
namespace {
struct Score {
    float peak = 0;
    double spread = 0;
    explicit Score(const ColumnPage& page) {
        const auto& used = page.used;
        peak = *std::max_element(used.begin(), used.end());
        const double mean = std::accumulate(used.begin(), used.end(), 0.) / used.size();
        for (double h : used) spread += (h - mean) * (h - mean);
    }
    bool improves(const Score& other) const {
        return peak <= other.peak && spread < other.spread;
    }
};

float ceiling(double value) {
    const auto f = static_cast<float>(value);
    return f < value ? std::nextafter(f, INFINITY) : f;
}
} // namespace

void balance_columns(const Axes& axes, const ColumnPage& natural, const ColumnTrial& trial) {
    const auto n = axes.columns;
    const auto extent = axes.block_size();
    const auto total = std::accumulate(natural.used.begin(), natural.used.end(), 0.);
    if (total <= 0) return;
    auto best = Score(natural);
    const auto optimal = [&](const ColumnPage& page) {
        const auto [low, high] = std::minmax_element(page.used.begin(), page.used.end());
        return *high <= *low + page.smallest_line;
    };
    if (optimal(natural)) return;

    ColumnLimits selected(n, extent);
    bool restore = false;
    const auto try_limits = [&](const ColumnLimits& limits) {
        auto page = trial(limits);
        restore = true;
        if (!page) return false;
        const Score score(*page);
        if (score.improves(best)) {
            selected = limits;
            best = score;
            restore = false;
        }
        return true;
    };

    // Equal lines have a direct solution. Spread remainder lines across
    // the first tracks so the last one cannot be several lines shorter.
    // The layout pass verifies all keeps, citation budgets and the exact
    // source frontier even when a chapter only appears to be uniform.
    if (const auto step = natural.smallest_line; step > 0 && total / step <= 500000) {
        const auto lines = static_cast<std::size_t>(std::round(total / step));
        // Mirror fit_lines' sequential advances. A single multiplication
        // rounds differently for fractional leading and can drop a line.
        float base = 0;
        for (std::size_t i = 0; i < lines / n; ++i) base += step;
        ColumnLimits proposal(n, std::min(extent, std::max(step, base)));
        std::fill_n(proposal.begin(), lines % n, std::min(extent, base + step));
        if (proposal != selected) {
            auto page = trial(proposal);
            restore = true;
            if (page && Score(*page).improves(best)) {
                if (optimal(*page)) return;
                best = Score(*page);
                selected = std::move(proposal);
                restore = false;
            }
        }
    }

    // A smaller common limit is only a probe. Floats, widows and changes
    // in the number of repeated headers can make feasibility non-monotone.
    // Retain the best verified distribution and bound the number of trials.
    float high = best.peak, low = 0;
    float limit = std::min(high, ceiling(total / n));
    for (unsigned pass = 0; pass < 7 && low < limit && limit < high; ++pass) {
        if (try_limits(ColumnLimits(n, limit))) {
            high = std::min(limit, best.peak);
            if (best.spread == 0) break;
        } else low = limit;
        limit = std::midpoint(low, high);
    }
    if (restore && !trial(selected))
        throw std::logic_error("Layout could not reproduce the selected column boundary");
}

} // namespace bookcore::html::typeset
