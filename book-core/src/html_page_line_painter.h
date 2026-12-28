#pragma once
// Lines to paint. Places the atoms of one line of a prepared paragraph,
// with the boxes, decorations and annotations around them, on a page or in
// a local line. Chooses no breaks, and does not know what the next line is.

#include "html_page_background.h"
#include "html_page_decoration.h"
#include "html_page_line.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace bookcore::html::typeset {

// Where the ids, links and media of painted lines go.
struct PaintHost {
    std::function<void(const std::string& id, const Box&)> anchor;
    // Moved by dx and dy, with no hits outside of the window.
    std::function<void(const LocalTargets&, float dx, float dy, const Box* window)> publish;
    std::function<BackgroundView()> view;  // of the page painted now
};

Box intersect(const Box& a, const Box& b);
void warn(Scene& scene, const std::string& note);
void image_targets(const detail::InlineImage& image, const Box& box, LocalTargets& out);

class LinePainter {
public:
    LinePainter(ParagraphBuffer& paragraph, const Axes& axes, Platform& platform, const PageOptions& options,
                Scene& scene, PaintHost host)
        : p(paragraph), axes(axes), platform(platform), options(options), scene(scene), host(std::move(host)) {}
    LinePainter(const LinePainter&) = delete;  // refers to its owner

    // Paint the line that starts at the buffer's first atom and move on to
    // the next. Into the scene, or with local, into that line of its own.
    void paint_line(const Block& b, const LineMetrics& line, detail::FloatLine area, float slot,
                    LocalLine* local = nullptr);
    void paint_inline_box(const InlineBoxLayout& layout, float u, float y, float slot, LocalLine* local);

    // The inline boxes with an id painted since the last call.
    std::vector<std::pair<std::string, Box>> take_frame_boxes() { return std::exchange(frame_boxes, {}); }

private:
    // Line fragments of inline boxes with a border-image, gathered while a
    // line is painted and drawn once per fragment beneath its text.
    struct FrameRun {
        const InlineFrame* frame;
        std::vector<Command>* out;
        std::size_t at;
        float u0, u1, y;  // the frame's em box
        bool opens, closes;
    };

    std::vector<Command>& commands(LocalLine* local) { return local ? local->commands : scene.commands; }

    void put_line(const Block& b, std::size_t end, float indent, float main_v, float base,
                  float slot,
                  float left, float width, float baseline, LocalLine* local);
    void paint_row(Row& row, float u, float v, float thickness, float slot, float baseline,
                   LocalLine* local, float measure, RubyAlign align, float inset_limit = 0);
    void paint_math(const MathLayout& math, const Box& box);
    void picture_targets(const detail::InlineImage& image, const Box& box, LocalLine* local);

    std::vector<std::size_t> visual_order(std::size_t begin, std::size_t end) const;
    void move_edges(std::size_t begin, std::size_t end);
    template <typename At> std::vector<double> justification(const Block& b, std::size_t count, At at, double slack) const;

    void measure_frames(const Block& b, std::size_t stop);
    std::pair<float, float> joined_frame(const FrameRun& run) const;
    void gather_frames(const Cell& cell, float u, float span, float y, std::vector<Command>& out);
    std::vector<Command> flush_frame_runs(LocalLine* local, float slot);
    void gather_decorations(const Cell& cell, float u, float span, float y);
    void enter_fade(const FadeRef& next, LocalLine* local, float slot);
    void paint_decoration_runs(LocalLine* local, float slot);
    void flush_decorations(LocalLine* local, float slot);

    ParagraphBuffer& p;
    const Axes& axes;
    Platform& platform;
    const PageOptions& options;
    Scene& scene;
    PaintHost host;

    std::vector<FrameRun> frame_runs;
    std::vector<DecorationRun> decoration_runs;
    std::vector<std::pair<std::string, Box>> frame_boxes;
    std::size_t line_begin = 0;  // the line's first command
    bool line_marks = false;
    FadeRef line_fade;  // the inline box being painted as a group
    bool line_fades = false;
    bool annotating = false;  // painting a ruby annotation row
};

} // namespace bookcore::html::typeset
