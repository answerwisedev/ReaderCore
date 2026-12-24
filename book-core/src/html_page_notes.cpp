#include "html_page_notes.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <unordered_set>

namespace bookcore::html::typeset {

void NotePager::initialize(float extent, std::vector<Note>&& notes,
                           const std::unordered_map<std::uint32_t, LinkInfo>& links,
                           Layout layout, std::function<void()> check) {
    extent_ = capacity_ = extent;
    layout_ = std::move(layout);
    check_ = std::move(check);
    std::unordered_map<std::string, std::size_t> targets;
    entries_.reserve(notes.size());
    for (auto& note : notes) {
        const auto n = entries_.size();
        targets.emplace("#" + note.id, n);
        for (const auto& b : note.blocks) for (const auto& piece : b.pieces) {
            for (const auto& span : piece.base) owners_.emplace(span.node, n);
            for (const auto& span : piece.annotation) owners_.emplace(span.node, n);
        }
        entries_.push_back({std::move(note), {}, false});
    }
    for (const auto& [node, link] : links) {
        if (!link.in_body) continue;
        if (const auto found = targets.find(link.href); found != targets.end())
            references_.emplace(node, found->second);
    }
}

// Shape complete paragraphs only as far as a whole sheet could consume.
// One line beyond the sheet distinguishes a continuation from a finished
// note even if later paragraphs are empty. The initial reservation and
// final expansion can then use the same prefix without reshaping any line.
void NotePager::prepare(std::size_t index, std::size_t begin) {
    auto& entry = entries_[index];
    auto& rows = entry.rows;
    while (entry.next_block < entry.note.blocks.size() &&
           (begin >= rows.size() || rows.back().bottom - rows[begin].top <= extent_)) {
        check_();
        const auto& b = entry.note.blocks[entry.next_block];
        auto lines = layout_(b);
        const auto first = rows.size(), limit = first + lines.size();
        std::vector<Line> batch;
        batch.reserve(lines.size());
        std::size_t work = 0;
        double bottom = rows.empty() ? 0 :
            rows.back().bottom + std::max(0.f, float(joined(rows.back().paragraph->after, b.before)));
        for (auto& line : lines) {
            work += 1 + line.commands.size();
            if (work + work_ > detail::scene_command_limit)
                throw std::length_error("Footnote shaping limit reached");
            const double top = bottom;
            if (&line == &lines.front()) bottom += b.pad_top;
            bottom += line.height;
            if (&line == &lines.back()) bottom += b.pad_bottom;
            if (!(bottom > top && std::isfinite(bottom)))
                throw Unplaceable("Invalid footnote line height");
            if (bottom - top > extent_)
                throw Unplaceable("Footnote line exceeds page extent");
            batch.push_back({std::move(line), &b, top, bottom, first, limit});
        }
        // Publish each batch atomically. A cancellation in a later paragraph
        // can reuse these rows without advancing a committed source position.
        rows.insert(rows.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
        entry.work += work;
        work_ += work;
        ++entry.next_block;
    }
    if (rows.empty()) throw std::invalid_argument("Empty footnote");
}

void NotePager::collect(std::uint32_t node, std::vector<std::size_t>& targets) const {
    const auto ref = references_.find(node);
    if (ref == references_.end() || entries_[ref->second].done) return;
    if (std::find(targets.begin(), targets.end(), ref->second) == targets.end()) {
        if (targets.size() == max_parts)
            throw std::length_error("Too many footnotes on one line");
        targets.push_back(ref->second);
    }
}

// Give each citation a first line before expanding the notes in citation
// order. Prefix heights avoid rescanning a long note at every page break.
// Discard paragraph margins at a page boundary, retaining them inside a part.
bool NotePager::allocate(NotePage& page, double available, bool allow_defer, Budget budget) const {
    page.height = 0;
    page.deferred = false;
    for (auto& part : page.parts) {
        const auto& row = entries_[part.index].rows.at(part.begin);
        part.end = part.begin;
        part.gap = part.height = 0;
        if (page.deferred) continue;
        const auto gap = row.text.height * (page.height ? .25 : .5);
        const auto height = row.bottom - row.top;
        if (page.height + gap + height > available) {
            if (!allow_defer) return false;
            page.deferred = true;
            continue;
        }
        part.gap = gap;
        part.height = height;
        page.height += gap + part.height;
        ++part.end;
    }
    // While the body can still grow, share the sheet with the notes.
    // A mandatory first line takes precedence over this soft allocation.
    // When body fitting ends, return all unused space to the notes.
    if (budget == Budget::FirstLines && !page.deferred) return true;
    if (budget != Budget::Fill) available = std::min(available, std::max(page.height, capacity_ / 2.));
    // Complete compact notes before giving a long continuation any extra
    // lines. This keeps a return link with the text that explains it.
    for (auto& part : page.parts) {
        if (part.end == part.begin) break;
        const auto& rows = entries_[part.index].rows;
        const auto height = rows.back().bottom - rows[part.begin].top;
        if (height + part.gap <= capacity_ / 2. && height - part.height <= available - page.height) {
            part.end = rows.size();
            page.height += height - part.height;
            part.height = height;
        }
    }
    for (auto& part : page.parts) {
        if (part.end == part.begin) break;
        const auto& rows = entries_[part.index].rows;
        if (part.end == rows.size()) continue;
        const auto top = rows[part.begin].top;
        const auto limit = top + part.height + (available - page.height);
        const auto stop = std::upper_bound(rows.begin() + part.end, rows.end(), limit,
            [](double v, const Line& line) { return v < line.bottom; });
        part.end = stop - rows.begin();
        if (part.end < rows.size() && rows[part.end].first < part.end) {
            const auto& next = rows[part.end];
            const auto& b = *next.paragraph;
            const auto first = std::max(part.begin, next.first);
            const auto latest = next.limit - std::min(next.limit - first, b.widows);
            const auto preferred = std::min(part.end, latest);
            if (!b.avoid_inside && preferred >= first + b.orphans) part.end = preferred;
            else if (first > part.begin) part.end = first;
            // Never defer the sole paragraph in the fragment indefinitely.
        }
        const auto height = rows[part.end - 1].bottom - top;
        page.height += height - part.height;
        part.height = height;
    }
    return true;
}

NotePage NotePager::start(bool waiting_float, float capacity) {
    capacity_ = capacity;
    NotePage page{pending_};
    if (page.parts.empty()) return page;
    for (const auto& part : page.parts) prepare(part.index, part.begin);
    // A long carried note may otherwise take half of every sheet, pushing
    // a waiting figure past many pages even when both could make progress.
    allocate(page, capacity_, true, waiting_float ? Budget::FirstLines : Budget::Shared);
    if (page.height <= 0) {
        // On a note-only sheet the separator may be dropped, but never
        // shrink or clip a line that is taller than the whole sheet.
        auto& part = page.parts.front();
        const auto& row = entries_[part.index].rows[part.begin];
        const auto height = row.bottom - row.top;
        part.height = page.height = height;
        ++part.end;
    }
    return page;
}

void NotePager::share_after_floats(NotePage& page, float bottom) const {
    if (page.parts.empty() || page.deferred) return;
    if (!allocate(page, std::max(page.height, double(capacity_) - bottom), false))
        throw std::logic_error("Float displaced a reserved footnote line");
}

bool NotePager::reserve(NotePage& page, const std::vector<std::size_t>& targets,
                        float available, bool fresh) {
    if (targets.empty()) return true;
    NotePage trial = page;
    for (const auto index : targets) {
        if (std::any_of(trial.parts.begin(), trial.parts.end(),
                        [index](const NotePart& part) { return part.index == index; })) continue;
        if (trial.parts.size() == max_parts) return false;
        prepare(index, 0);
        trial.parts.push_back({index});
    }
    if (trial.parts.size() == page.parts.size()) return true;
    if (!allocate(trial, available, fresh)) return false;
    if (!fresh) {
        for (auto i = page.parts.size(); i < trial.parts.size(); ++i) {
            const auto& part = trial.parts[i];
            const auto& rows = entries_[part.index].rows;
            if (part.end < rows.size() && part.gap + rows.back().bottom <= capacity_ / 2.)
                return false;
        }
    }
    page = std::move(trial);
    return true;
}

void NotePager::paint(NotePage& page, float body, Scene& scene, const Axes& axes, float slot, const Anchor& anchor,
                      const PublishTargets& publish) {
    if (page.parts.empty()) return;
    if (!page.deferred) {
        // Reuse the minimum already proven to fit. Subtraction of two
        // rounded block coordinates must not lose the final reserved line.
        if (!allocate(page, std::max(page.height, double(capacity_) - body), false, Budget::Fill))
            throw std::logic_error("Footnote allocation lost a reserved line");
    }
    double y = axes.block_size() - page.height;
    for (const auto& part : page.parts) {
        if (part.begin == part.end) break;
        const auto& entry = entries_[part.index];
        const auto& rows = entry.rows;
        y += part.gap;
        if (!part.begin)
            anchor(entry.note.id, axes.map(0, y, axes.inline_size(), part.height, slot), &entry.note.text);
        double side_top = y;
        for (auto n = part.begin; n < part.end; ++n) {
            if (n % 128 == 0) check_();
            const auto& line = rows[n];
            const auto top = y + (line.top - rows[part.begin].top);
            const auto first = !n || rows[n - 1].paragraph != line.paragraph;
            const auto last = n + 1 == rows.size() || rows[n + 1].paragraph != line.paragraph;
            const auto& b = *line.paragraph;
            const auto advance = b.margins.width(axes.inline_size());
            const auto start = top + (first ? b.pad_top : 0);
            const auto box = axes.map(b.margins.start, start, advance, line.text.height, slot);
            const auto origin = axes.map(b.content.start, start, 0, 0, slot);
            const auto rule = [&](const detail::BorderRule& edge, const Box& bounds) {
                if (!(edge.size > 0 && (edge.color >> 24))) return;
                Command c{};
                c.kind = CommandKind::Fill;
                c.color = edge.color;
                c.box = bounds;
                scene.commands.push_back(std::move(c));
            };
            if (first) {
                anchor(b.id, box, nullptr);
                side_top = top;
                rule(b.top_rule, axes.map(b.margins.start, top, advance, b.top_rule.size, slot));
            }
            const auto bottom = top + (line.bottom - line.top);
            if (last || n + 1 == part.end) {
                const auto& a = b.inline_start_rule;
                const auto& z = b.inline_end_rule;
                rule(a, axes.map(b.margins.start, side_top, a.size, bottom - side_top, slot));
                rule(z, axes.map(axes.inline_size() - b.margins.end - z.size, side_top,
                                 z.size, bottom - side_top, slot));
            }
            if (last) rule(b.bottom_rule, axes.map(b.margins.start, bottom - b.bottom_rule.size,
                                                   advance, b.bottom_rule.size, slot));
            if (scene.commands.size() + line.text.commands.size() > detail::scene_command_limit)
                throw std::length_error("Scene command limit reached");
            for (auto cmd : line.text.commands) {
                translate_command(cmd, origin.x, origin.y);
                scene.commands.push_back(std::move(cmd));
            }
            publish(line.text, origin.x, origin.y);
        }
        y += part.height;
    }
}

bool NotePager::continues(const NotePage& page) const {
    return std::any_of(page.parts.begin(), page.parts.end(), [&](const NotePart& part) {
        return part.end < entries_[part.index].rows.size();
    });
}

void NotePager::begin_page() {
    original_ = pending_;
}

void NotePager::stage(NotePage&& page) {
    if (page.parts.empty()) return;
    // All potentially throwing allocations precede changes to any entry.
    pending_.reserve(page.parts.size());
    staged_.insert(staged_.end(), page.parts.begin(), page.parts.end());
    pending_.clear();
    for (auto& part : page.parts) {
        auto& entry = entries_[part.index];
        part.begin = part.end;
        if (part.end == entry.rows.size()) entry.done = true;
        else pending_.push_back(part);
    }
}

void NotePager::rewind() noexcept {
    for (const auto& part : staged_) entries_[part.index].done = false;
    staged_.clear();
    // stage never shrinks capacity and original_ was copied from pending_.
    pending_.assign(original_.begin(), original_.end());
}

void NotePager::commit() noexcept {
    for (const auto& part : staged_) {
        auto& entry = entries_[part.index];
        if (part.end == entry.rows.size()) {
            work_ -= entry.work;
            std::vector<Line>().swap(entry.rows);
        } else {
            for (auto n = part.begin; n < part.end; ++n)
                std::vector<Command>().swap(entry.rows[n].text.commands);
        }
    }
    staged_.clear();
    original_.clear();
}

void NotePager::save(detail::CheckpointWriter& writer) const {
    if (empty()) return;
    writer.word(pending_.size());
    for (const auto& part : pending_) {
        writer.word(part.index);
        writer.word(part.begin);
    }
}

std::vector<NotePart> NotePager::read(detail::CheckpointReader& reader) const {
    std::vector<NotePart> parts;
    if (empty()) return parts;
    const auto count = reader.word();
    if (count > max_parts) throw std::invalid_argument("Invalid number of footnote continuations");
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = reader.word(), line = reader.word();
        if (index >= entries_.size()) throw std::invalid_argument("Unknown footnote continuation");
        parts.push_back({index, line});
    }
    return parts;
}

void NotePager::restore(std::vector<NotePart> parts, const Scene& prefix, const Offsets& consumed,
                        const std::unordered_map<std::uint32_t, const TextNode*>& nodes) {
    if (empty()) return;
    check_();
    const auto missing = entries_.size();
    std::vector<std::size_t> order(missing, missing);
    std::size_t next = 0;
    for (const auto& c : prefix.commands) {
        const auto found = references_.find(c.text_node);
        if (found != references_.end() && order[found->second] == missing)
            order[found->second] = next++;
    }
    std::unordered_set<std::string_view> started;
    for (const auto& a : prefix.anchors) if (a.footnote) started.insert(a.id);

    // Only unfinished notes need shaping. Verify both their ordering and
    // the precise source offsets implied by the completed lines.
    std::unordered_map<std::size_t, std::size_t> pending;
    Offsets offsets;
    std::size_t previous = 0;
    for (const auto& part : parts) {
        if (order[part.index] == missing || order[part.index] < previous)
            throw std::invalid_argument("Invalid footnote continuation order");
        previous = order[part.index] + 1;
        pending.emplace(part.index, part.begin);
        if (part.begin >= detail::scene_command_limit)
            throw std::invalid_argument("Excessive footnote continuation");
        prepare(part.index, part.begin);
        const auto& rows = entries_[part.index].rows;
        if (part.begin >= rows.size()) throw std::invalid_argument("Invalid footnote continuation line");
        for (std::size_t i = 0; i < part.begin; ++i)
            for (const auto& c : rows[i].text.commands)
                if (c.text_node) offsets[c.text_node] = c.source_end;
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        check_();
        const bool referenced = order[i] != missing;
        const bool complete = referenced && !pending.contains(i);
        const auto& note = entries_[i].note;
        if (started.contains(note.id) != (complete || (referenced && pending.at(i) > 0)))
            throw std::invalid_argument("Inconsistent footnote anchor");
        for (const auto& b : note.blocks) for (const auto& piece : b.pieces) {
            const auto validate = [&](const Span& span) {
                if (span.style.hidden || span.generated) return;
                const auto source = std::string_view(nodes.at(span.node)->text)
                    .substr(span.begin, span.end - span.begin);
                const auto last = source.find_last_not_of(" \n\r\t\f");
                if (last == std::string_view::npos) return;
                const auto expected = complete ? (piece.ruby ? span.end : span.begin + last + 1)
                    : offsets.contains(span.node) ? offsets.at(span.node) : 0;
                const auto actual = consumed.contains(span.node) ? consumed.at(span.node) : 0;
                // A space before an inline backlink is visible if the two
                // runs share a line, but collapses at a line boundary.
                if (actual != expected && !(complete && actual > expected && actual <= span.end))
                    throw std::invalid_argument("Footnote checkpoint does not match source");
            };
            for (const auto& span : piece.base) validate(span);
            for (const auto& span : piece.annotation) validate(span);
        }
    }
    for (std::size_t i = 0; i < entries_.size(); ++i)
        entries_[i].done = order[i] != missing && !pending.contains(i);
    for (const auto& part : parts)
        for (std::size_t i = 0; i < part.begin; ++i)
            std::vector<Command>().swap(entries_[part.index].rows[i].text.commands);
    pending_ = std::move(parts);
}

} // namespace bookcore::html::typeset
