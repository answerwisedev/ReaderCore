#pragma once

#include "book/core/epub_publication.h"

#include <chrono>
#include <memory>

namespace bookcore::epub {

using MediaTime = std::chrono::microseconds;

// SMIL clocks. Fractional input rounds to the nearest microsecond.
[[nodiscard]] std::optional<MediaTime> parse_media_clock(std::string_view clock);

struct MediaClip {
    std::string resource;
    MediaTime begin{};
    // An omitted end means the physical end of this recording.
    std::optional<MediaTime> end;
};

// Groups and cues use zero-based indices. The body is group zero. Each
// group contains a half-open range of cues, including nested sequences.
struct OverlayGroup {
    std::string id;
    std::optional<std::size_t> parent;
    std::vector<std::string> types;
    std::optional<NavigationTarget> text;
    std::size_t first = 0, last = 0;
};

struct OverlayCue {
    std::string id;
    std::size_t group = 0;
    std::vector<std::string> types;
    NavigationTarget text;
    // A par containing only text is an explicit host playback step.
    std::optional<MediaClip> audio;
};

struct MediaOverlay {
    std::string href;
    std::vector<OverlayGroup> groups;
    std::vector<OverlayCue> cues;
};

struct MediaOverlayLimits {
    PublicationLimits xml;
    std::size_t maximum_document_bytes = 8 * 1024 * 1024;
    std::size_t maximum_output_bytes = 32 * 1024 * 1024;
    std::size_t maximum_cues = 50000;
};

// Load only the SMIL associated with this spine item. A shared SMIL is
// returned in full. Audio and chapter bytes stay lazy. An unbound item
// returns nullopt. A malformed binding or resource throws PublicationError.
[[nodiscard]] std::optional<MediaOverlay> read_media_overlay(
    ResourceProvider& resources, const Publication& book, std::size_t spine_index,
    const MediaOverlayLimits& limits = {});

struct PlaybackOptions {
    // Durations measured by the decoder, keyed by decoded recording path,
    // and text-only step durations supplied by the host, keyed by cue.
    std::unordered_map<std::string, MediaTime> recordings;
    std::unordered_map<std::size_t, MediaTime> text;
    std::vector<std::string> skip_types;
};

struct PlaybackStep {
    std::size_t cue = 0;
    std::optional<MediaTime> start, duration;
};

struct PlaybackPosition {
    std::size_t step = 0, cue = 0;
    MediaTime offset{}; // Within the cue.
    std::optional<MediaTime> elapsed; // Within this overlay after filtering.
    std::optional<MediaTime> recording; // Within the physical media.
    friend bool operator==(const PlaybackPosition&, const PlaybackPosition&) = default;
};

// Immutable snapshot. Timing uses half-open intervals, independently of
// the speed of the player. Rebuild after discovering recording durations
// or changing skip preferences. Resume by original cue and offset.
class OverlayTimeline {
public:
    explicit OverlayTimeline(const MediaOverlay& overlay, const PlaybackOptions& options = {});
    ~OverlayTimeline();
    [[nodiscard]] std::span<const PlaybackStep> steps() const &;
    std::span<const PlaybackStep> steps() const && = delete;
    [[nodiscard]] std::optional<MediaTime> duration() const;
    // Unknown durations limit absolute seeking to the known prefix.
    [[nodiscard]] std::optional<PlaybackPosition> seek(MediaTime elapsed) const;
    [[nodiscard]] std::optional<PlaybackPosition> position(
        std::size_t cue, MediaTime offset = {}) const;
    // A repeated or overlapping clip can have several matches, in SMIL order.
    [[nodiscard]] std::vector<PlaybackPosition> at_audio(
        std::string_view resource, MediaTime recording) const;
    [[nodiscard]] std::optional<PlaybackPosition> start_of(std::string_view document) const;
    // Continue after the nearest enclosing group of a chosen epub:type.
    [[nodiscard]] std::optional<PlaybackPosition> escape(
        std::size_t cue, std::string_view type) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bookcore::epub
