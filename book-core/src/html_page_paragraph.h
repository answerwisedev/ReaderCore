#pragma once
// Text to lines. Shapes the pieces of a block, finds where they may be
// divided, and chooses the lines for a measure. Paints nothing, and does
// not know which page the lines go to.

#include "html_page_line.h"
#include "html_page_shaper.h"
#include "html_page_table.h"

#include <functional>
#include <map>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace bookcore::html::typeset {

// Widths only. Keys own their text: a nested table is laid out from a
// copy. Never reuse a shaped command with another cell's node.
using WidthKey = std::tuple<std::uint32_t, float, std::string, std::string,
                            std::string, bool, int, std::string>;
inline constexpr std::size_t width_cache_limit = 4096;

// What a paragraph asks of the layout around it.
struct ParagraphHost {
    // An inline block, laid out for a line of this width and strut, which
    // may be this high.
    std::function<Cell(const InlineBlockBox&, float available, float leading, float room)> inline_block;
    // A picture that cannot be read.
    std::function<void(const detail::InlineImage&)> missing;
};

class ParagraphBuilder {
public:
    ParagraphBuilder(ParagraphBuffer& paragraph, const Axes& axes, Platform& platform, const PageOptions& options,
                     TextShaper& shaper, const std::unordered_map<std::uint32_t, LinkInfo>& links, ParagraphHost host)
        : p(paragraph), axes(axes), platform(platform), options(options), shaper(shaper), links(links),
          host(std::move(host)) {}
    ParagraphBuilder(const ParagraphBuilder&) = delete;  // refers to its owner

    // Leaves the atoms and lines of the block in the buffer. With
    // intrinsic, only measures how narrow and how wide its text can be.
    void prepare(const Block& b, float width, CellWidths* intrinsic = nullptr, bool retain = false);
    // A float has less room than the page around it. Its pictures shrink to
    // what its own margins, frame and padding leave them.
    void prepare_within(const Block& b, float width, float room, CellWidths* intrinsic = nullptr);

    double line_width(const LineMetrics& line, bool shrink) const;

    // Floats can interrupt a paragraph: remember where its lines ended.
    bool keeps_ends = false;
    // Another table: its words are not those measured before.
    void forget_widths() { grapheme_widths.clear(); }

    // While it lives, text may run on up to the page edge.
    struct RoomAfter {
        ParagraphBuilder& self;
        float outer = self.text_room;
        RoomAfter(ParagraphBuilder& s, float room) : self(s) { self.text_room = room; }
        RoomAfter(const RoomAfter&) = delete;
        ~RoomAfter() { self.text_room = outer; }
    };

private:
    struct WordBreakAt {
        std::uint32_t byte;
        bool marked;  // a hyphen is added here
    };

    Cell shape(const Span& span, std::string_view utf8, std::uint32_t offset, Orientation vo,
               bool rtl = false, std::uint32_t script = 0,
               std::string_view context = {}, std::uint32_t context_begin = 0,
               std::uint32_t width_feature = 0);
    Cell mark(const Span& span);
    std::optional<std::string> encoded_text(const std::string& plain);
    void prepare_bidi(const Block& b, const std::string& plain, const std::string& meant,
                      const std::vector<detail::ParagraphBidi::Control>& controls);
    std::vector<WordBreakAt> breaks(const Span& span, std::uint32_t offset, const std::string& word,
                                    std::span<const std::uint32_t> inner);
    bool fits_in_parts(const Block& b, const Cell& cell, const Span& span, std::uint32_t offset, Orientation vo);
    void edge_breaks(const Block& b, const std::string& plain);
    void prepare_text(const Block& b, float width, CellWidths* intrinsic = nullptr, bool retain = false);
    void note_frame_edges(const Block& b);
    void begin_frames(const Span& s, std::uint32_t at);
    void begin_frames(Cell& cell);
    void lose_space(const Span& s, std::uint32_t from, std::uint32_t to);
    void trim_space(std::string& plain, const Span* within = nullptr, std::uint32_t to = 0);
    bool add_marker(const Block& b, std::string& plain);
    void allow_breaks(const Block& b, const std::string& plain, const std::vector<unsigned char>& opportunities,
                      bool inside_marker);
    void measure_intrinsic(const Block& b, CellWidths& widths);
    FirstLineEnd first_line_end(const Block& b, std::size_t at) const;

    PunctuationTrims punctuation(std::span<detail::ParagraphItem> items);
    void plan(const Block& b, bool retain);
    void select_lines(const Block& b, std::span<const detail::ParagraphItem> items, bool capped,
                      const PunctuationTrims& trims);
    void add_emphasis();
    const detail::InlineAlign* line_object(const Cell& cell) const;
    void fit_inline_images(const Block& b, LineMetrics& line);

    static constexpr std::size_t cut_limit = 2048;

    ParagraphBuffer& p;
    const Axes& axes;
    Platform& platform;
    const PageOptions& options;
    TextShaper& shaper;
    const std::unordered_map<std::uint32_t, LinkInfo>& links;
    ParagraphHost host;
    std::map<WidthKey, float> grapheme_widths;
    float line_room = std::numeric_limits<float>::infinity();
    float text_room = 0;  // from the start of the current text to the page edge
};

} // namespace bookcore::html::typeset
