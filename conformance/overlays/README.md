# Play a narrated EPUB

*The Night Post* is an original illustrated story with a 47.5-second
[synthetic English recording](assets/README.md). Its EPUB contains a SMIL
document, a title and twelve sentences. Each passage has an authored clip.
The walk down to the harbor crosses a page boundary at the larger type size.

## Listen and change the layout

Build the [reference renderer](../../examples/render/README.md). Run from the
repository root with Python 3.9 or newer.

~~~sh
exe=build-reference/examples/reader-render
out=build-reference/layout/overlays
python3 conformance/overlays/check.py "$exe" --out "$out"
~~~

Open the generated `index.html` locally. Play or pause, select a line on the
page, change speed or drag the time control. Choose 360 × 500 and size 26.
At 18.610 seconds, two pages highlight the same sentence. On a narrow screen
the viewer stacks the two highlighted excerpts. The EPUB provides a single
interval for that sentence, so the viewer shows both parts together without
estimating word timings. Changing width, font size or layout engine keeps
the current time. The original EPUB, MP3 and renderer reports are in the
same directory. Keep them together.

The preview uses the [native report](../../examples/render/README.md#epub-media-overlays)
for display and a local HTML audio element for decoding. This book uses a
single contiguous recording starting at zero. Its timeline and its recording
clock coincide. Other books may play clips from several recordings, skip
parts of a track or use the same clip twice.

## Native playback

Open the publication as usual. The package exposes media metadata in
`Publication::media_overlays`. Call [read_media_overlay](../../book-core/include/book/core/epub_media_overlay.h)
for the current **zero-based** spine index. The call reads one SMIL resource
on demand and returns an empty optional for a document with no binding. It
throws `PublicationError` for invalid bindings or unreadable overlays.
Keep ordinary reading available when an overlay fails.

1. Use `OverlayTimeline::start_of` for the first playable cue in a chapter.
   A single overlay can serve multiple chapters. When a cue targets a new
   resource, open that document. Use the book's
   [navigation index](../navigation/README.md) to identify a spine occurrence.
2. Pass recording lengths from the host decoder in `PlaybackOptions::recordings`.
   An omitted clip start defaults to zero. An omitted end means the end of
   its recording. With a known recording length the timeline clips an
   excessive end and omits a clip entirely beyond the recording. Use
   `options.text` for measured text-only durations. Unknown lengths leave
   the total and subsequent start times unset. Earlier timed steps remain
   seekable, and cue-relative positioning still works.
3. The host uses `steps()` in playback order. For an audio step play the
   recording named by the cue from the requested recording offset until the
   effective end. A text-only step can use [speech synthesis](../reading/README.md).
   The host chooses the voice and controls decoding, rate, pause and focus.
   Use `skip_types` to omit groups or cues by EPUB type, and
   `escape(cue, type)` to leave a nested structure.
4. Enable `Platform::wants_reading_order()` on the layout host. Use
   [OverlayTextIndex](../../book-core/include/book/core/epub_overlay_index.h)
   to find the target's semantic node, source ranges and boxes. A missing ID
   or a cue in a different chapter yields no local target. A target without
   a fragment names the whole document. Apply page slices or
   [fixed placements](../fixed/README.md) to convert scene coordinates to
   screen coordinates. For SVG pass the same font callback for layout and
   rasterization. Individual SVG regions expose geometry without inventing
   DOM byte ranges for painted text.

This example follows the **playback clock** of an overlay with known
durations. Use `at_audio(path, position)` for decoder callbacks that only
supply a physical recording time. If several intervals match, use the
currently scheduled step to disambiguate them.

```cpp
#include <book/core/epub_overlay_index.h>

using namespace bookcore::epub;
using bookcore::html::Scene;
using bookcore::html::TextGeometry;

struct NarratedChapter {
    OverlayTimeline playback;
    OverlayTextIndex text;

    NarratedChapter(const MediaOverlay& smil, const PlaybackOptions& options,
                    std::string_view href, const Scene& scene)
        : playback(smil, options), text(smil, href, scene) {}

    std::vector<TextGeometry> at_time(MediaTime elapsed) const {
        if (auto pos = playback.seek(elapsed)) return text.highlights(pos->cue);
        return {};
    }

    std::vector<PlaybackPosition> at_selection(bookcore::html::TextAnchor anchor) const {
        std::vector<PlaybackPosition> result;
        for (auto cue : text.cues_at(anchor))
            if (auto p = playback.position(cue)) result.push_back(*p);
        return result;
    }
};
```

Keep the scene alive for the text index. Build a new text index after reflow.
Retain the timeline while timings and preferences stay unchanged. For
resuming, save publication identity, SMIL resource, original cue and offset.
Revalidate them against the book and call `position(cue, offset)` after
changing playback preferences. Semantic node numbers and physical pages
belong to the current layout.

## Verification and limits

- [check.py](check.py) reads the EPUB and SMIL independently. It compares
  native clips, groups and byte ranges with the book, locates word centers
  in the actual page fragments and checks for missing or repeated source
  content across eight layouts. Cache replay and resume must preserve the
  same layout's targets. Different layouts can break lines and pages freely.
- The [browser test](check_gallery.cjs) uses the
  [Playwright setup](../fixed/browser.md). Chromium and WebKit decode the
  local recording with the media element muted. The test checks 13 cues,
  both sides of each boundary, selection in three window widths, pause,
  reflow and automatic page changes during a complete double-speed playthrough.
- [w3c.py](w3c.py) checks 21 Media Overlays samples from a pinned
  [W3C EPUB Tests revision](https://github.com/w3c/epub-tests/tree/41a08f90ec71ae3d57bce69f1c69949f884bdca5/tests).
  It validates SMIL targets, timing data and projected boxes, including an
  ordinary rendering control. W3C audio playback, synthesized voice quality
  and dynamic CSS highlighting require separate host testing. These checks
  do not establish full EPUB reading system conformance.

~~~sh
node conformance/overlays/check_gallery.cjs "$out"
python3 examples/render/test_overlay.py "$exe"
# Optional download of pinned W3C books. Use --fixtures for subsequent offline runs.
python3 conformance/overlays/w3c.py "$exe" --out build-reference/w3c-overlays
python3 conformance/overlays/w3c.py "$exe" --out build-reference/w3c-offline \
  --fixtures build-reference/w3c-overlays/fixtures
~~~

The parser implements a local-resource subset of
[EPUB media overlays](https://www.w3.org/TR/epub-33/#sec-media-overlays).
Only manifest audio resources and XHTML or SVG text targets bound to the
same SMIL are supported. It handles nested sequences, text-only cues,
explicit fragments by ID and
[SMIL clocks](https://www.w3.org/TR/SMIL3/smil-timing.html#q22).
Time intervals are half-open, in integer microseconds. Remote audio,
`xml:base`, extended fragment schemes and encrypted audio playback are
outside this implementation. An unresolved fragment remains unmatched.
Hosts can apply publisher active classes using the package metadata and the
[current reading system specification](https://www.w3.org/TR/epub-rs-33/#sec-media-overlays).
The reference viewer highlights the projected boxes.

The default budgets are 8 MiB of SMIL, 100,000 XML nodes, depth 64,
50,000 cues and 32 MiB of expanded group and cue data. Each attribute
value is limited to 64 KiB. Local styles in standalone SVGs can use leading
`@import` declarations for all media or screens. The resolver bounds nesting,
imports and bytes and reports cyclic or unsupported imports. It does not
evaluate general CSS media queries.
