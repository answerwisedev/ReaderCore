#pragma once

#include "html_page_model.h"
#include "html_checkpoint.h"

namespace bookcore::html::typeset {

// A trial only owns line ranges. Rejecting a candidate line (including a
// widow/orphan adjustment) never consumes any of the note's source text.
struct NotePart {
    std::size_t index = 0, begin = 0, end = 0;
    double gap = 0, height = 0;
};
struct NotePage {
    std::vector<NotePart> parts;
    double height = 0;
    bool deferred = false;
};

class NotePager {
public:
    using Layout = std::function<std::vector<LocalLine>(const Block&)>;
    using Anchor = std::function<void(const std::string&, Box, const std::string*)>;
    using Offsets = std::unordered_map<std::uint32_t, std::uint32_t>;
    static constexpr std::size_t max_parts = 128;

    void initialize(float extent, std::vector<Note>&& notes,
                    const std::unordered_map<std::uint32_t, LinkInfo>& links,
                    Layout layout, std::function<void()> check);
    bool empty() const { return entries_.empty(); }
    bool owns(std::uint32_t node) const { return owners_.contains(node); }
    NotePage start(bool waiting_float, float capacity);
    void share_after_floats(NotePage& page, float bottom) const;
    void collect(std::uint32_t node, std::vector<std::size_t>& targets) const;
    bool reserve(NotePage& page, const std::vector<std::size_t>& targets,
                 float available, bool fresh);
    void paint(NotePage& page, float body, Scene& scene, const Axes& axes, float slot, const Anchor& anchor,
               const PublishTargets& publish);
    bool continues(const NotePage& page) const;
    // Columns advance a provisional continuation. Keep their glyphs until
    // all tracks and the final page callback have succeeded.
    void begin_page();
    void stage(NotePage&& page);
    void rewind() noexcept;
    void commit() noexcept;
    bool pending() const { return !pending_.empty(); }

    void save(detail::CheckpointWriter& writer) const;
    std::vector<NotePart> read(detail::CheckpointReader& reader) const;
    void restore(std::vector<NotePart> parts, const Scene& prefix, const Offsets& consumed,
                 const std::unordered_map<std::uint32_t, const TextNode*>& nodes);
private:
    struct Line {
        LocalLine text;
        const Block* paragraph = nullptr;
        double top = 0, bottom = 0;
        std::size_t first = 0, limit = 0;
    };
    struct Entry {
        Note note;
        std::vector<Line> rows;
        bool done = false;
        std::size_t work = 0, next_block = 0;
    };
    std::vector<Entry> entries_;
    std::unordered_map<std::uint32_t, std::size_t> references_, owners_;
    std::vector<NotePart> pending_, original_, staged_;
    Layout layout_;
    std::function<void()> check_;
    std::size_t work_ = 0;
    float extent_ = 0, capacity_ = 0;
    void prepare(std::size_t index, std::size_t begin);
    enum class Budget { FirstLines, Shared, Fill };
    bool allocate(NotePage& page, double available, bool allow_defer, Budget budget = Budget::Shared) const;
};

} // namespace bookcore::html::typeset
