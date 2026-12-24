#pragma once

#include "book/core/bidi_engine.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace bookcore::html::detail {

// CSS direction controls exist only in the UAX #9 analysis buffer. The line
// breaker, glyph sources, caret positions and copied text use the original
// normalized paragraph offsets. This map has one entry per inline boundary.
class ParagraphBidi {
public:
    struct Control {
        std::size_t offset;
        std::string_view value;
    };

    ParagraphBidi(std::string_view text, const std::vector<Control>& controls, bool rtl) {
        std::string decorated;
        if (!controls.empty()) {
            decorated.reserve(text.size() + controls.size() * 3);
            std::size_t cursor = 0;
            for (const auto& event : controls) {
                const auto at = std::min(text.size(), event.offset);
                if (at < cursor) throw std::invalid_argument("Disordered inline bidi controls");
                decorated.append(text.substr(cursor, at - cursor));
                gaps_.push_back({at, decorated.size(), decorated.size() + event.value.size()});
                decorated += event.value;
                cursor = at;
            }
            decorated.append(text.substr(cursor));
            text = decorated;
        }
        analysis_ = text::BidiAnalysis::analyze(text, rtl ? text::BaseDirection::RightToLeft :
                                                          text::BaseDirection::LeftToRight);
        for (const auto& script : analysis_->scripts()) {
            const auto start = logical(script.source_begin), end = logical(script.source_end);
            if (start < end) scripts_.push_back({start, end, script.script_tag});
        }
    }

    const auto& scripts() const { return scripts_; }

    std::vector<text::BidiRun> logical_runs() const {
        std::vector<text::BidiRun> out;
        const auto& ps = analysis_->paragraphs();
        for (std::size_t i = 0; i < ps.size(); ++i)
            if (ps[i].content_end > ps[i].source_begin)
                append(out, analysis_->line(i, ps[i].source_begin, ps[i].content_end));
        std::ranges::sort(out, {}, &text::BidiRun::source_begin);
        return out;
    }

    std::vector<text::BidiRun> visual_runs(std::size_t begin, std::size_t end) const {
        const auto left = physical(begin), right = physical(end);
        const auto& ps = analysis_->paragraphs();
        const auto p = std::upper_bound(ps.begin(), ps.end(), left, [](auto pos, const auto& para) {
            return pos < para.source_end;
        });
        if (p == ps.end() || right > p->source_end)
            throw std::logic_error("Line outside directional paragraph");
        std::vector<text::BidiRun> out;
        append(out, analysis_->line(p - ps.begin(), left, right));
        return out;
    }
private:
    struct Gap { std::size_t plain, start, end; };
    std::vector<Gap> gaps_;
    std::optional<text::BidiAnalysis> analysis_;
    std::vector<text::ScriptRun> scripts_;

    std::uint32_t logical(std::size_t at) const {
        auto it = std::upper_bound(gaps_.begin(), gaps_.end(), at,
            [](auto value, const auto& gap) { return value < gap.start; });
        if (it == gaps_.begin()) return static_cast<std::uint32_t>(at);
        const auto& gap = *--it;
        return static_cast<std::uint32_t>(gap.plain + (at > gap.end ? at - gap.end : 0));
    }

    std::uint32_t physical(std::size_t at) const {
        auto it = std::upper_bound(gaps_.begin(), gaps_.end(), at,
            [](auto value, const auto& gap) { return value < gap.plain; });
        if (it == gaps_.begin()) return static_cast<std::uint32_t>(at);
        const auto& gap = *--it;
        return static_cast<std::uint32_t>(gap.end + at - gap.plain);
    }

    void append(std::vector<text::BidiRun>& out, const text::BidiLine& line) const {
        for (const auto& run : line.visual_runs) {
            const auto start = logical(run.source_begin), end = logical(run.source_end);
            if (start < end) out.push_back({start, end, run.embedding_level});
        }
    }
};

} // namespace bookcore::html::detail
