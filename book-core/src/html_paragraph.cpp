#include "html_paragraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace bookcore::html::detail {
namespace {

constexpr std::size_t max_breakpoints = 4096;
constexpr std::uint32_t max_candidates = 65536;

struct Point {
    LineEnd end;
    double before = 0, after = 0;
    double space_before = 0, space_after = 0;
    bool required = false, emergency = false;
    const Discretionary* cut = nullptr;
    std::size_t index = 0;
    double adjacent_space = 0;
    double hang = 0;
};

std::vector<Point> points(std::span<const ParagraphItem> items) {
    std::vector<Point> result(1);
    result.reserve(items.size() + 1);
    double width = 0, space = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        if (!std::isfinite(item.width) || item.width < 0)
            throw std::invalid_argument("Non-finite or negative advance");
        if (const auto join = item.join_before; join != 0) {
            if (!(join > 0 && i && join <= item.width && join <= items[i - 1].width) ||
                item.space || item.mandatory || !item.cuts.empty() ||
                items[i - 1].space || items[i - 1].mandatory || !items[i - 1].cuts.empty())
                throw std::invalid_argument("Invalid contextual advance");
            // Keep the unadjusted end of a line breaking here. Move the
            // next line's origin with the running sum to cancel the join
            // for a line starting here as well.
            width -= join;
            result.back().after -= join;
        }
        if (item.lead != 0) {
            if (!(item.lead > 0 && item.lead <= item.width)) throw std::invalid_argument("Invalid opening trim");
            if (i && result.back().end == LineEnd{i} && !items[i - 1].mandatory) result.back().after += item.lead;
        }
        std::size_t index = 0;
        const auto separator = i + 1 < items.size() && items[i + 1].space ? items[i + 1].width :
                               i && items[i - 1].space ? items[i - 1].width : 0.f;
        for (const auto& cut : item.cuts) {
            result.push_back({{i, cut.byte, cut.mark > 0}, width + cut.prefix + cut.mark,
                              width + item.width - cut.suffix, space, space, false, false, &cut, index++, separator});
        }
        const bool required = i + 1 == items.size() || item.mandatory;
        const auto trimmed = item.space ? item.width : 0;
        width += item.width;
        space += trimmed;
        // A boundary just before a space or br must consume it as well.
        if (!required && (items[i + 1].space || items[i + 1].mandatory)) continue;
        result.push_back({{i + 1}, width - trimmed, width, space - trimmed, space,
                          required, !required && !item.break_after});
        if (!required) result.back().hang = item.space && i ? items[i - 1].hang : item.hang;
        if (item.tail != 0 && !required) {
            if (!(item.tail > 0)) throw std::invalid_argument("Invalid hyphen");
            result.back().before += item.tail;
            result.back().end.mark = true;
        }
    }
    return result;
}

double measure(const Point& start, const Point& end) {
    if (start.cut && end.cut && start.end.next == end.end.next) {
        if (start.index >= end.cut->internal.size()) return std::numeric_limits<double>::infinity();
        return end.cut->internal[start.index];
    }
    return end.before - start.after;
}

// The last confirmed point is also the suffix's origin. Keep its original
// coordinates and cut index: a line may start and end inside the same word.
std::span<const Point> suffix(std::span<const Point> points, std::span<const LineEnd> frozen,
                              const std::function<void()>& cancel) {
    if (frozen.empty()) return points;
    if (frozen.size() >= points.size() - 1)
        throw std::invalid_argument("Frozen paragraph needs an unfinished line");
    std::size_t at = 0;
    for (const auto& line : frozen) {
        const auto& start = points[at];
        if (line.next < start.end.next || (line.next == start.end.next && line.byte <= start.end.byte))
            throw std::invalid_argument("Non-increasing frozen paragraph break");
        for (++at; at < points.size(); ++at) {
            if (at % 256 == 0 && cancel) cancel();
            if (points[at].end == line) break;
            if (points[at].required)
                throw std::invalid_argument("Frozen paragraph skips a mandatory break");
        }
        if (at + 1 >= points.size() || !std::isfinite(measure(start, points[at])))
            throw std::invalid_argument("Invalid frozen paragraph break");
    }
    return points.subspan(at);
}

// Penalize unusually loose lines and repeated hyphenation. The final line
// stays ragged. An isolated short last line still contributes to the cost.
double demerit(const Point& start, const Point& end, double available, double used,
               bool justify, unsigned prior_pairs) {
    const auto slack = std::max(0., available - used);
    const double relative = available > 0 ? slack / available : 0;
    const auto spaces = end.space_before - start.space_after;
    // With no interior gap, compare the empty margin of an isolated
    // word or prefix to its adjacent separator. Otherwise dropping the
    // last adjustable gap can make a nearly empty line appear cheaper
    // than two ordinary words. Scripts without spaces use relative slack.
    const auto stretch = spaces > 0 ? spaces :
        std::max({end.space_after - end.space_before, start.space_after - start.space_before,
                  end.adjacent_space});
    double cost = 1;
    if (end.required) {
        if (start.end.next || start.end.byte) {
            const auto shortfall = std::max(0., relative - .75);
            cost += 48 * shortfall * shortfall;
        }
    } else if (justify && stretch > 0) {
        // Shrink is less forgiving than expansion. Both costs are relative
        // to measured space advances, independently of font size or DPI.
        const double change = (used <= available || spaces <= 0) ? slack / stretch :
                              (used - available) / (max_space_shrink * spaces);
        const double ratio = std::min(32., change);
        cost += ratio * ratio * (1 + ratio);
    } else {
        cost += (justify ? 120 : 30) * relative * relative;
    }
    // A run of three or more marks is harder to scan than a pair. Use
    // a squared penalty on the number of preceding marks, capped at three.
    // A narrow measure can still require several legal cuts within a word.
    if (end.end.mark) {
        const double preceding = start.end.mark ? 1 + prior_pairs : 0;
        cost += preceding ? 5 * preceding * preceding : .8;
    }
    if (end.emergency) cost += 1e6;
    return cost;
}

double line_width(const LineOptions& options, std::size_t line) {
    return (line < options.measures.size() ? options.measures[line] : options.width) + line_rounding;
}

struct State {
    double cost = std::numeric_limits<double>::infinity();
    std::uint32_t path = 0;
};

struct Link {
    std::uint32_t point, previous;
};

bool optimized(std::span<const Point> points, const LineOptions& options, LinePlan& plan,
               const std::function<void()>& cancel) {
    if (points.size() > max_breakpoints) {
        plan.stats.fallback = ParagraphFallback::BreakpointLimit;
        return false;
    }
    if (points.size() == 1) return true;
    // A line must consume a breakpoint. Ignore unreachable rows and merge
    // paths as soon as every remaining line has the ordinary width.
    auto rows = std::min(options.measures.size(), points.size() - 1);
    while (rows && options.measures[rows - 1] == options.width) --rows;

    // One, two, or three or more consecutive marked lines at a breakpoint.
    // During the variable-width prefix, keep only two layers of scores.
    // Every saved backpointer requires a successful candidate relaxation,
    // so memory is bounded by breakpoints + candidates, never their product.
    constexpr unsigned histories = 3;
    using Scores = std::array<State, histories>;
    std::vector<Scores> states(points.size());
    // A marked origin supplies the first mark. Carry only the number of
    // additional consecutive marks needed by the capped run penalty.
    unsigned initial = 0;
    if (points.front().end.mark)
        for (auto n = options.frozen.size(); n > 1 && initial + 1 < histories; --n) {
            if (!options.frozen[n - 2].mark) break;
            ++initial;
        }
    states[0][initial].cost = 0;
    State complete;
    std::vector<Link> paths(1);
    using Position = std::pair<std::size_t, unsigned>;
    std::vector<Position> reached;
    const auto advance = [&](std::size_t i, unsigned pairs, std::size_t row,
                             std::vector<Scores>& target) {
        const auto& current = states[i][pairs];
        if (!std::isfinite(current.cost)) return true;
        const auto& start = points[i];
        const auto width = line_width(options, row);
        const auto available = width - (i == 0 ? options.indent : 0);
        for (auto j = i + 1; j < points.size(); ++j) {
            if (plan.stats.candidates == max_candidates) {
                plan.stats.fallback = ParagraphFallback::CandidateLimit;
                return false;
            }
            if (plan.stats.candidates++ % 256 == 0 && cancel) cancel();
            const auto& end = points[j];
            const auto natural = measure(start, end);
            const auto used = std::max(natural - end.hang, std::min(natural, double(available)));
            const auto shrink = options.justify && !end.required ?
                                max_space_shrink * (end.space_before - start.space_after) : 0.;
            if (used - shrink <= available || (i == 0 && used <= width &&
                                               end.end.next <= 1 && !end.end.byte)) {
                const auto cost = current.cost +
                    demerit(start, end, available, used, options.justify, pairs);
                const auto history = start.end.mark && end.end.mark ?
                    std::min(pairs + 1, histories - 1) : 0u;
                const bool last = j + 1 == points.size();
                auto& next = last ? complete : target[j][history];
                if (cost < next.cost) {
                    if (row < rows && !last && !std::isfinite(next.cost))
                        reached.emplace_back(j, history);
                    paths.push_back({static_cast<std::uint32_t>(j), current.path});
                    next = {cost, static_cast<std::uint32_t>(paths.size() - 1)};
                }
            }
            if (end.required || (!end.end.byte && used - shrink > available)) break;
        }
        return true;
    };

    if (rows) {
        std::vector<Scores> next(points.size());
        std::vector<Position> active{{0, initial}};
        for (std::size_t row = 0; row < rows && !active.empty(); ++row) {
            // Clear only visited entries, including for a long, narrow float
            // where each row may have just one reachable breakpoint.
            for (auto [i, pairs] : active) {
                if (!advance(i, pairs, row, next)) return false;
                states[i][pairs] = {};
            }
            states.swap(next);
            active.swap(reached);
            reached.clear();
        }
    }
    // Beyond the last float, only the breakpoint and hyphen history affect
    // future cost. Forward edges can update the same score table in place.
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
        for (unsigned pairs = 0; pairs < (points[i].end.mark ? histories : 1u); ++pairs)
            if (!advance(i, pairs, rows, states)) return false;
    if (!std::isfinite(complete.cost)) {
        plan.stats.fallback = ParagraphFallback::NoPath;
        return false;
    }
    if (options.limit > options.width)
        for (auto path = complete.path; path; path = paths[path].previous)
            if (points[paths[path].point].emergency) {
                plan.stats.fallback = ParagraphFallback::NoPath;
                return false;
            }
    for (auto path = complete.path; path; path = paths[path].previous)
        plan.lines.push_back(points[paths[path].point].end);
    std::reverse(plan.lines.begin(), plan.lines.end());
    return true;
}

void greedy(std::span<const Point> points, const LineOptions& options, LinePlan& plan,
            const std::function<void()>& cancel) {
    for (std::size_t i = 0; i + 1 < points.size();) {
        const auto& start = points[i];
        const auto available = line_width(options, plan.lines.size()) - (i == 0 ? options.indent : 0);
        auto legal = i, last = i;
        const auto search = [&](bool overflows) {
            for (auto j = i + 1; j < points.size(); ++j) {
                if (plan.stats.candidates++ % 256 == 0 && cancel) cancel();
                const auto& end = points[j];
                if (overflows && end.emergency && !end.required && j + 1 < points.size()) continue;
                const auto used = measure(start, end) - end.hang;
                if (used > available) {
                    // A word that runs out does so up to its first break.
                    if (end.end.byte && !(overflows && last == i)) continue;
                    if (last == i && (!overflows || used <= options.limit)) last = j;
                    break;
                }
                last = j;
                if (!end.emergency) legal = j;
                if (end.required) break;
            }
        };
        // The rest of a run that was too long stays within its lines.
        if (options.limit > available && !start.emergency) search(true);
        if (last == i) search(false);
        if (last == i) throw std::logic_error("No paragraph progress");
        i = legal != i ? legal : last;
        plan.lines.push_back(points[i].end);
    }
}

} // namespace

LinePlan plan_lines(std::span<const ParagraphItem> items, const LineOptions& options,
                    const std::function<void()>& cancel) {
    if (!(options.width > 0) || !std::isfinite(options.width) ||
        !std::isfinite(options.indent) || options.indent > options.width)
        throw std::invalid_argument("Invalid paragraph measure");
    for (float width : options.measures)
        if (!std::isfinite(width) || width < 0)
            throw std::invalid_argument("Invalid line measure");
    LinePlan plan;
    const auto all = points(items);
    const auto candidates = suffix(all, options.frozen, cancel);
    auto remaining = options;
    if (!options.frozen.empty()) remaining.indent = 0;
    if (options.strategy == ParagraphStrategy::Greedy ||
        !optimized(candidates, remaining, plan, cancel)) greedy(candidates, remaining, plan, cancel);
    if (!options.frozen.empty())
        plan.lines.insert(plan.lines.begin(), options.frozen.begin(), options.frozen.end());
    plan.stats.lines = static_cast<std::uint32_t>(plan.lines.size());
    for (const auto& end : plan.lines) if (end.mark) ++plan.stats.hyphens;
    return plan;
}

} // namespace bookcore::html::detail
