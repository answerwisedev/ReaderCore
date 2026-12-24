#if defined(NDEBUG)
#error "Float tests require assertions"
#endif
#include "../src/html_page_floats.h"

#include <cassert>
#include <limits>
#include <random>

using namespace bookcore::html;
using namespace bookcore::html::detail;

namespace {
constexpr FloatSide left = FloatSide::Left, right = FloatSide::Right;
constexpr float infinity = std::numeric_limits<float>::infinity();

void parallel_and_clear() {
    FloatBands bands(120);
    assert(bands.lines(0, 20, 100, 20).empty());
    assert((bands.line(0, 20, 120, 20) == FloatLine{0, 0, 120}));
    assert((bands.place(left, 0, 30, 60, 100) == Box{0, 0, 30, 60}));
    assert((bands.place(left, 0, 20, 25, 100) == Box{30, 0, 20, 25}));
    assert((bands.place(right, 0, 40, 40, 100) == Box{80, 0, 40, 40}));
    assert(bands.clear(3, FloatSide::None) == 3);
    assert(bands.clear(3, FloatSide::Both) == 60);
    assert(bands.clear(3, right) == 40);
    assert(bands.clear(70, left) == 70);
    assert((bands.lines(0, 20, 100, 10) == std::vector<FloatLine>{
        {50, 0, 30}, {50, 20, 30}, {30, 40, 90}}));
    assert((bands.lines(25, 10, 100, 2) == std::vector<FloatLine>{{30, 25, 50}, {30, 35, 50}}));
    assert((bands.line(10, 10, 31, 100) == FloatLine{30, 25, 50}));
    assert((bands.line(10, 10, 51, 100) == FloatLine{30, 40, 90}));
    assert((bands.line(10, 10, 91, 100) == FloatLine{0, 60, 120}));
    assert(!bands.place(right, 0, 91, 41, 100));
    // Failed placement must not shift either the ordering frontier or a side.
    assert((bands.place(right, 0, 50, 30, 100) == Box{30, 25, 50, 30}));
    assert((bands.place(left, 0, 10, 20, 100) == Box{30, 55, 10, 20}));
    assert((bands.place(right, 0, 10, 10, 100) == Box{110, 55, 10, 10}));
    assert(bands.clear(0, left) == 75 && bands.clear(0, right) == 65);
}

void whole_line_and_gaps() {
    FloatBands bands(100);
    assert((bands.place(left, 5, 60, 10, 100) == Box{0, 5, 60, 10}));
    assert((bands.place(right, 15, 60, 10, 100) == Box{40, 15, 60, 10}));
    assert((bands.place(left, 36, 100, 9, 100) == Box{0, 36, 100, 9}));
    // Endpoint contact is harmless. A slot spanning both staggered floats
    // cannot take text, even though each individual y has 40 units free.
    assert((bands.line(0, 5, 100, 5) == FloatLine{0, 0, 100}));
    assert((bands.line(0, 15, 0, 15) == FloatLine{60, 0, 40}));
    assert((bands.line(0, 16, 1, 100) == FloatLine{0, 15, 40}));
    assert((bands.line(0, 16, 41, 100) == FloatLine{0, 45, 100}));
    assert((bands.lines(0, 10, 100, 20) == std::vector<FloatLine>{
        {60, 0, 40}, {0, 15, 40}, {0, 25, 100}, {0, 45, 100}}));
    assert(!bands.line(35, 12, 0, 56));
    assert(bands.lines(36, 10, 54, 2).empty());
    assert((bands.lines(36, 10, 55, 2) == std::vector<FloatLine>{{0, 45, 100}}));
    assert(bands.lines(45, 10, infinity, 10).empty());
}

void inputs_and_fractional_boxes() {
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    for (float invalid : {0.f, -1.f, infinity, nan}) {
        try { FloatBands bad(invalid); assert(false); }
        catch (const std::invalid_argument&) {}
    }
    FloatBands bands(100.5f);
    for (float invalid : {0.f, -1.f, infinity, nan}) {
        assert(!bands.place(left, 1, invalid, 2, infinity));
        if (invalid == 0) continue;
        assert(!bands.place(right, 1, 2, invalid, infinity));
        assert(!bands.line(1, invalid, 2, infinity));
    }
    // Lines without height have a place, too.
    assert(bands.line(1, 0, 2, infinity)->y == 1);
    assert(!bands.place(FloatSide::Both, 0, 1, 1, 5));
    assert(!bands.place(FloatSide::None, 0, 1, 1, 5));
    assert(!bands.place(left, -1, 10, 1, 5));
    assert(!bands.place(left, 0, 101, 1, 5));
    assert(!bands.line(0, 1, nan, 5));
    assert(!bands.line(0, 1, 1, nan));
    assert(!bands.line(1e30f, 1, 1, infinity)); // leading cannot advance y
    assert(bands.clear(0, FloatSide::Both) == 0);
    assert((bands.place(right, 1.25f, 40.25f, 13.5f, infinity) ==
            Box{60.25f, 1.25f, 40.25f, 13.5f}));
    assert((bands.place(left, 0, 60.25f, 3.75f, infinity) == Box{0, 1.25f, 60.25f, 3.75f}));
    assert(bands.lines(1.25f, 2.5f, infinity, 0).empty());
    assert((bands.line(1.25f, 2.5f, 0, infinity) == FloatLine{0, 5, 60.25f}));
    assert((bands.line(1.25f, 2.5f, 60.5f, infinity) == FloatLine{0, 14.75f, 100.5f}));
}

// A deliberately simple independent oracle. Integer inputs make trying every
// possible y exhaustive, including prior positions queried after more floats.
void compare_with_rectangles() {
    struct Placed { FloatSide side; Box box; };
    std::mt19937 random(1789);
    const auto pick = [&](unsigned n) { return static_cast<float>(random() % n); };
    for (int trial = 0; trial < 40; ++trial) {
        std::vector<Placed> placed;
        FloatBands bands(64);
        const auto find = [&](float top, float height, float minimum) -> std::optional<FloatLine> {
            for (float y = top; y + height <= 100; ++y) {
                float lo = 0, hi = 64;
                for (const auto& [side, b] : placed) {
                    if (y >= b.y + b.height || y + height <= b.y) continue;
                    if (side == left) lo = std::max(lo, b.x + b.width);
                    else hi = std::min(hi, b.x);
                }
                if (hi > lo && hi - lo >= minimum) return FloatLine{lo, y, hi - lo};
            }
            return std::nullopt;
        };
        float last_top = 0, bottom = 0;
        for (int i = 0; i < 45; ++i) {
            const auto side = pick(2) ? left : right;
            const auto w = 1 + pick(50), h = 1 + pick(23), top = pick(29);
            const auto expected = find(std::max(last_top, top), h, w);
            const auto box = bands.place(side, top, w, h, 100);
            assert(bool(box) == bool(expected));
            if (box) {
                const auto x = expected->x + (side == left ? 0 : expected->width - w);
                assert((*box == Box{x, expected->y, w, h}));
                placed.push_back({side, *box});
                last_top = box->y;
                bottom = std::max(bottom, box->y + h);
            }
            assert(bands.clear(0, FloatSide::Both) == bottom);
            const auto y = pick(89), leading = 1 + pick(25), min_width = pick(66);
            assert(bands.line(y, leading, min_width, 100) == find(y, leading, min_width));
            std::vector<FloatLine> rows;
            for (float cursor = y; cursor < bottom && rows.size() < 12;) {
                const auto row = find(cursor, leading, 0);
                if (!row) break;
                rows.push_back(*row);
                cursor = row->y + leading;
            }
            assert(bands.lines(y, leading, 100, 12) == rows);
        }
    }
}

void many_releases() {
    // All rectangles start together, with a different release point per pair.
    // A fresh scan of all rectangles on every placement or rejection is quadratic.
    constexpr unsigned count = 20000;
    FloatBands bands(2 * count);
    for (unsigned i = count; i; --i) {
        assert(bands.place(left, 0, 1, float(i), infinity));
        assert(bands.place(right, 0, 1, float(i), infinity));
    }
    for (unsigned i = 0; i < count; ++i)
        assert(!bands.place(left, 0, 2 * count, 1, count));
    assert((bands.line(0, 1, count, infinity) == FloatLine{count / 2, count / 2, count}));
    assert((bands.place(left, 0, 2 * count, 1, infinity) == Box{0, count, 2 * count, 1}));
}
}

int main() {
    parallel_and_clear();
    whole_line_and_gaps();
    inputs_and_fractional_boxes();
    compare_with_rectangles();
    many_releases();
}
