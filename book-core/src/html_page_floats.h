#pragma once

#include "book/core/html_document.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>

namespace bookcore::html::detail {

enum class FloatSide { None, Left, Right, Both };

// Distance from the two edges of the containing track. Float exclusions
// intersect this interval. They do not consume the same margin twice.
struct InlineInsets {
    float start = 0, end = 0;
    // The part that only fills up the track beside a box of a fixed width.
    float slack_start = 0, slack_end = 0;
    float width(float track) const {
        const float right = track - end;
        const float available = right - start;
        return start + available > right ? std::nextafter(available, 0.f) : available;
    }
    float slack() const { return slack_start + slack_end; }
    float fixed() const { return start + end - slack(); }
    // The same box in a track that is `extra` wider than planned.
    InlineInsets in_track(float extra) const {
        if (!(slack() > 0)) return *this;
        const float k = std::max(0.f, slack() + extra) / slack();
        return {start + slack_start * (k - 1), end + slack_end * (k - 1), slack_start * k, slack_end * k};
    }
    void translate(const InlineInsets& outer) {
        start += outer.start;
        end += outer.end;
        slack_start += outer.slack_start;
        slack_end += outer.slack_end;
    }
};

struct FloatLine {
    float x, y, width;
    bool operator==(const FloatLine&) const = default;
};

// One page's exclusions in content coordinates. All boxes and line intervals
// are half-open. Margins belong to the supplied float dimensions. The caller
// applies paragraph gaps before passing the first available y coordinate.
class FloatBands {
    static constexpr float infinity = std::numeric_limits<float>::infinity();

    // A span ends at bottom. Edges are signed so both sides use the maximum
    // intrusion (left x, negative right x). From the last float top onwards,
    // floats can only expire and available width can only increase.
    struct Span { float bottom, edge; };
    struct Profile {
        std::vector<Span> past, future;
        float bottom = 0;
        explicit Profile(float edge) : future{{infinity, edge}} {}

        // Each span moves to the completed prefix or is covered at most once.
        // Store future spans backwards to edit the nearest spans as a stack.
        void add(float y, float end, float edge) {
            while (future.back().bottom <= y) {
                past.push_back(future.back());
                future.pop_back();
            }
            if (y > (past.empty() ? 0.f : past.back().bottom))
                past.push_back({y, future.back().edge});
            while (future.back().bottom <= end) future.pop_back();
            future.push_back({end, edge});
            bottom = std::max(bottom, end);
        }

        std::size_t size() const { return past.size() + future.size(); }
        Span operator[](std::size_t i) const {
            return i < past.size() ? past[i] : future[size() - i - 1];
        }
        std::size_t index(float y) const {
            std::size_t lo = 0, hi = size() - 1;
            while (lo < hi) {
                const auto mid = lo + (hi - lo) / 2;
                if ((*this)[mid].bottom <= y) lo = mid + 1;
                else hi = mid;
            }
            return lo;
        }
        float at(float y) const { return (*this)[index(y)].edge; }
    };

    // Text may still start above a later float. A sliding maximum covers the
    // entire line height, even when the left and right peaks occur at different
    // heights. Rejected lines jump to an edge release without rescanning spans.
    struct Window {
        const Profile& side;
        std::size_t next;
        std::deque<Span> peaks;
        Window(const Profile& side, float top) : side(side), next(side.index(top)) {}

        Span max(float top, float end) {
            while (!peaks.empty() && peaks.front().bottom <= top) peaks.pop_front();
            while (!next || side[next - 1].bottom < end) {
                const auto span = side[next++];
                while (!peaks.empty() && peaks.back().edge <= span.edge) peaks.pop_back();
                peaks.push_back(span);
            }
            return peaks.front();
        }
    };

    struct Gap {
        float left, right;
        float width() const {
            const float w = right - left;
            return left + w > right ? std::nextafter(w, 0.f) : w;
        }
        bool fits(float required) const { return right > left && width() >= required; }
    };

    float width_, last_top_ = 0;
    // The paragraph interval supplies the outer limits, including
    // negative margins. An absent float must impose no extra restriction.
    Profile left_{-infinity}, right_{-infinity};

    Gap gap(float y, InlineInsets inset) const {
        return {std::max(inset.start, left_.at(y)), std::min(width_ - inset.end, -right_.at(y))};
    }

    // From last_top_ on, binary-search both lists of possible release edges.
    // Even repeated failed requests on a crowded page take O(log² n) time.
    float release(const Profile& side, float y, float required, InlineInsets inset) const {
        auto lo = side.index(y), hi = side.size() - 1;
        while (lo < hi) {
            const auto mid = lo + (hi - lo) / 2;
            if (gap(side[mid].bottom, inset).fits(required)) hi = mid;
            else lo = mid + 1;
        }
        return side[lo].bottom;
    }

    // A line without height still has to find its place beside the floats.
    static float solid(float y, float height) {
        return height == 0 ? std::max(.01f, y * 1e-6f) : height;
    }

    static bool inside(float y, float height, float limit) {
        const float end = y + height;
        return end > y && std::isfinite(end) && end <= limit;
    }

public:
    explicit FloatBands(float width) : width_(width) {
        if (!(width > 0 && std::isfinite(width)))
            throw std::invalid_argument("Invalid float container width");
    }

    std::optional<Box> place(FloatSide side, float top, float width, float height,
                             float bottom_limit, InlineInsets inset = {}) {
        if ((side != FloatSide::Left && side != FloatSide::Right) ||
            !(top >= 0 && width > 0)) return std::nullopt;
        const auto slot = line(std::max(top, last_top_), height, width, bottom_limit, inset);
        if (!slot) return std::nullopt;
        const auto y = slot->y, end = y + solid(y, height);
        float x = slot->x;
        const float right = std::min(width_ - inset.end, -right_.at(y));
        if (side == FloatSide::Right) {
            x = std::max(slot->x, right - width);
            if (x + width > right) x = std::max(slot->x, std::nextafter(x, -infinity));
        }
        if (!(x + width > x && x + width <= right)) return std::nullopt;
        if (side == FloatSide::Left) left_.add(y, end, x + width);
        else right_.add(y, end, -x);
        last_top_ = y;
        return Box{x, y, width, height};
    }

    float clear(float top, FloatSide side) const {
        if (side == FloatSide::Left || side == FloatSide::Both) top = std::max(top, left_.bottom);
        if (side == FloatSide::Right || side == FloatSide::Both) top = std::max(top, right_.bottom);
        return top;
    }

    std::optional<FloatLine> line(float top, float leading, float min_width,
                                  float bottom_limit, InlineInsets inset = {}) const {
        leading = solid(top, leading);
        if (!(top >= 0 && min_width >= 0 && min_width <= inset.width(width_)) ||
            !inside(top, leading, bottom_limit)) return std::nullopt;
        if (top < last_top_) {
            Window left(left_, top), right(right_, top);
            while (top < last_top_) {
                const auto l = left.max(top, top + leading), r = right.max(top, top + leading);
                const Gap available{std::max(inset.start, l.edge), std::min(width_ - inset.end, -r.edge)};
                if (available.fits(min_width)) return FloatLine{available.left, top, available.width()};
                top = std::min(l.bottom, r.bottom);
                if (!inside(top, leading, bottom_limit)) return std::nullopt;
            }
        }
        auto available = gap(top, inset);
        if (!available.fits(min_width)) {
            top = std::min(release(left_, top, min_width, inset), release(right_, top, min_width, inset));
            if (!inside(top, leading, bottom_limit)) return std::nullopt;
            available = gap(top, inset);
        }
        return FloatLine{available.left, top, available.width()};
    }

    // Ordinary full-width lines after the last exclusion are implicit. When
    // a full-width float blocks the caller's initial y, include the first
    // usable line after the jump so its actual position is not lost.
    std::vector<FloatLine> lines(float top, float leading, float bottom_limit,
                                 std::size_t limit, InlineInsets inset = {}) const {
        std::vector<FloatLine> result;
        if (!(leading > 0)) return result;
        const float end = clear(0, FloatSide::Both);
        while (top < end && result.size() < limit) {
            const auto slot = line(top, leading, 0, bottom_limit, inset);
            if (!slot) break;
            result.push_back(*slot);
            top = slot->y + leading;
        }
        return result;
    }
};

} // namespace bookcore::html::detail
