#include "book/core/epub_media_overlay.h"

#include <algorithm>
#include <map>
#include <unordered_set>

namespace bookcore::epub {
namespace {
struct Interval {
    MediaTime begin, end, latest;
    std::size_t cue;
};

// A sorted range represents a balanced interval tree. The midpoint stores
// the latest clip end anywhere below it. Seeking within a long recording
// can discard complete runs of earlier clips, including overlapping clips.
MediaTime prepare(std::span<Interval> intervals) {
    if (intervals.empty()) return {};
    const auto mid = intervals.size() / 2;
    auto& item = intervals[mid];
    item.latest = std::max({item.end, prepare(intervals.first(mid)), prepare(intervals.subspan(mid + 1))});
    return item.latest;
}

void lookup(std::span<const Interval> intervals, MediaTime time, const OverlayTimeline& timeline,
            std::vector<PlaybackPosition>& matches) {
    if (intervals.empty() || intervals.front().begin > time) return;
    const auto mid = intervals.size() / 2;
    const auto& item = intervals[mid];
    if (item.latest <= time) return;
    lookup(intervals.first(mid), time, timeline, matches);
    if (item.begin > time) return;
    if (time < item.end)
        matches.push_back(timeline.position(item.cue, time - item.begin).value());
    lookup(intervals.subspan(mid + 1), time, timeline, matches);
}

[[noreturn]] void invalid() { throw std::invalid_argument("Invalid media overlay playback data"); }
} // namespace

struct OverlayTimeline::Impl {
    struct Ref {
        std::size_t group;
        std::optional<std::size_t> step;
        std::optional<MediaTime> begin;
    };

    std::vector<PlaybackStep> steps;
    std::vector<OverlayGroup> groups;
    std::vector<Ref> refs;
    std::map<std::string, std::vector<Interval>, std::less<>> tracks;
    std::map<std::string, std::size_t, std::less<>> documents;
    std::size_t known = 0;
    std::optional<MediaTime> total{MediaTime{}};

    Impl(const MediaOverlay& overlay, const PlaybackOptions& options) : groups(overlay.groups) {
        std::unordered_set<std::string_view> skip(options.skip_types.begin(), options.skip_types.end());
        const auto ignored = [&](const auto& types) {
            return std::ranges::any_of(types, [&](const auto& t) { return skip.contains(t); });
        };
        const auto count = overlay.cues.size();
        if (groups.empty() || groups.front().first != 0 || groups.front().last != count) invalid();
        std::vector<bool> filtered;
        std::vector<std::size_t> open;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            const auto& g = groups[i];
            if (g.first >= g.last || g.last > count || (i && g.first < groups[i-1].first)) invalid();
            while (!open.empty() && groups[open.back()].last <= g.first) open.pop_back();
            if (!i ? g.parent.has_value() :
                (open.empty() || g.parent != open.back() || g.last > groups[open.back()].last)) invalid();
            filtered.push_back((g.parent && filtered[*g.parent]) || ignored(g.types));
            open.push_back(i);
        }

        refs.reserve(count);
        steps.reserve(count);
        open.clear();
        std::size_t next = 0;
        for (std::size_t i = 0; i < count; ++i) {
            while (!open.empty() && groups[open.back()].last <= i) open.pop_back();
            while (next < groups.size() && groups[next].first == i) open.push_back(next++);
            const auto& cue = overlay.cues[i];
            if (open.empty() || cue.group != open.back() || cue.text.resource.empty()) invalid();
            auto& ref = refs.emplace_back(Ref{cue.group, {}, {}});
            if (filtered[cue.group] || ignored(cue.types)) continue;
            std::optional<MediaTime> duration;
            if (cue.audio) {
                const auto& clip = *cue.audio;
                if (clip.resource.empty() || clip.begin < MediaTime{} || clip.begin == MediaTime::max() ||
                    (clip.end && *clip.end <= clip.begin)) invalid();
                auto end = clip.end;
                if (const auto it = options.recordings.find(clip.resource); it != options.recordings.end()) {
                    if (it->second < MediaTime{}) invalid();
                    if (!end || *end > it->second) end = it->second;
                    // An entirely out-of-range source clip has no playable portion.
                    if (*end <= clip.begin) continue;
                }
                ref.begin = clip.begin;
                if (end) duration = *end - clip.begin;
                tracks[clip.resource].push_back({clip.begin, end.value_or(MediaTime::max()), {}, i});
            } else if (const auto it = options.text.find(i); it != options.text.end()) {
                if (it->second < MediaTime{}) invalid();
                if (it->second == MediaTime{}) continue;
                duration = it->second;
            }
            documents.try_emplace(cue.text.resource, i);
            ref.step = steps.size();
            steps.push_back({i, total, duration});
            if (!duration) total.reset();
            if (total) {
                if (*duration > MediaTime::max() - *total)
                    throw std::overflow_error("Media overlay duration exceeds clock range");
                *total += *duration;
                ++known;
            }
        }
        for (auto& [path, intervals] : tracks) {
            if (!std::ranges::is_sorted(intervals, {}, &Interval::begin))
                std::ranges::sort(intervals, {}, &Interval::begin);
            prepare(intervals);
        }
    }
};

OverlayTimeline::OverlayTimeline(const MediaOverlay& overlay, const PlaybackOptions& options)
    : impl_(std::make_unique<Impl>(overlay, options)) {}
OverlayTimeline::~OverlayTimeline() = default;
std::span<const PlaybackStep> OverlayTimeline::steps() const & { return impl_->steps; }
std::optional<MediaTime> OverlayTimeline::duration() const { return impl_->total; }

std::optional<PlaybackPosition> OverlayTimeline::position(std::size_t cue, MediaTime offset) const {
    const auto& ref = impl_->refs.at(cue);
    if (!ref.step || offset < MediaTime{}) return std::nullopt;
    const auto& step = impl_->steps[*ref.step];
    if (step.duration && offset >= *step.duration) return std::nullopt;
    PlaybackPosition result{*ref.step, cue, offset, {}, {}};
    if (step.start && offset <= MediaTime::max() - *step.start) {
        result.elapsed = *step.start + offset;
    }
    if (ref.begin) {
        if (offset >= MediaTime::max() - *ref.begin) return std::nullopt;
        result.recording = *ref.begin + offset;
    }
    return result;
}

std::optional<PlaybackPosition> OverlayTimeline::seek(MediaTime elapsed) const {
    if (elapsed < MediaTime{}) return std::nullopt;
    const auto steps_ = steps().first(impl_->known);
    const auto it = std::upper_bound(steps_.begin(), steps_.end(), elapsed,
        [](MediaTime t, const auto& s) { return t < *s.start; });
    if (it == steps_.begin()) return std::nullopt;
    const auto& step = *std::prev(it);
    return position(step.cue, elapsed - *step.start);
}

std::vector<PlaybackPosition> OverlayTimeline::at_audio(std::string_view path, MediaTime time) const {
    std::vector<PlaybackPosition> result;
    if (auto found = impl_->tracks.find(path); found != impl_->tracks.end())
        lookup(found->second, time, *this, result);
    if (result.size() > 1) std::ranges::sort(result, {}, &PlaybackPosition::cue);
    return result;
}

std::optional<PlaybackPosition> OverlayTimeline::start_of(std::string_view document) const {
    auto it = impl_->documents.find(document);
    if (it == impl_->documents.end()) return std::nullopt;
    return position(it->second);
}

std::optional<PlaybackPosition> OverlayTimeline::escape(std::size_t cue, std::string_view type) const {
    auto group = std::optional{impl_->refs.at(cue).group};
    while (group) {
        const auto& g = impl_->groups[*group];
        if (std::ranges::find(g.types, type) != g.types.end()) {
            const auto next = std::ranges::lower_bound(impl_->steps, g.last, {}, &PlaybackStep::cue);
            if (next != impl_->steps.end()) return position(next->cue);
            break;
        }
        group = g.parent;
    }
    return std::nullopt;
}
} // namespace bookcore::epub
