# First page benchmark

How much does a longer chapter delay the first visible text? `render.py` generates a
short XHTML chapter and a second chapter with the same prefix and ten times as many
paragraphs. It measures the reference host as a fresh native process for each sample.
Use a Release build, Python 3.9+ and macOS or Linux. The script uses the standard
library and the repository's [fixed Source Serif font](../fonts/README.md).

From the repository root, run a quick correctness and instrumentation check.

```sh
python3 conformance/benchmarks/render.py build-reference/examples/reader-render --smoke
```

For comparable measurements, run on an idle machine, record the build revision,
compiler flags, device and power settings, and retain the JSON alongside those notes.

```sh
for profile in narrow wide large; do
    python3 conformance/benchmarks/render.py build-reference/examples/reader-render \
        --profile "$profile" --output "build-reference/benchmark-$profile.json"
done
```

| Profile | Viewport in pixels | Font in pixels |
| --- | --- | --- |
| `narrow` (default) | 390 × 844 | 18 |
| `wide` | 960 × 720 | 18 |
| `large` | 390 × 844 | 26 |

## Sampling

The ordinary input has 32 numbered paragraphs, the long one 320. Smoke uses 14
and 140 paragraphs with a single measured sample and no warmup. The default run
uses one unrecorded warmup and 20 measured samples per chapter and mode. Override
the sample count with `--samples N` (1–200). Each invocation has a 30 second timeout.
Inputs, images and individual renderer reports live in a temporary directory.

For each chapter a separate unmeasured `--continuous` run establishes the first
viewport. The three measured modes rotate their starting order on each repetition.

| Mode | Work performed |
| --- | --- |
| `full` | Lay out the chapter, paginate and rasterize page one. |
| `preview` | Use `--preview` to also rasterize the continuous first viewport during staged layout. |
| `replay` | Use `--cache-replay` to serialize, deserialize and rebind fonts after full layout, before pagination. This measures an in-memory round trip. |

The script checks the full non-whitespace text in order and rejects missing glyphs,
warnings, inconsistent timings and empty cache replays. Within a run it requires
identical page geometry, fragments, text commands and final page PNG across modes.
A preview must match the continuous viewport. Pagination can end a page earlier
to keep a line intact. Appending the extra paragraphs must preserve both images.
PNG and layout hashes are local consistency checks for a single executable and host.

## Reading the numbers

Console pairs show p50 (median) and p95 (nearest rank, rounded up). A smoke sample
only checks that the pipeline runs. JSON includes platform metadata, input, font,
script and executable hashes, and `cases.<chapter>.modes.<mode>.runs` and `summary`.
Preview results include `earlyCount`, the number of callbacks before layout completed.

| Field | Meaning |
| --- | --- |
| `firstPaintMs` | Time from entering the renderer to completion of the first raster, including font and resource setup. Uses `previewPaintMs` in preview mode and `toFrameMs` otherwise. |
| `toFrameMs` | Time to the final paginated raster, before writing PNG and JSON. |
| `openMs`, `layoutMs`, `paginateMs`, `paintMs` | Setup, full scene construction, pagination plus page composition, and final rasterization. Layout includes any synchronous preview callback. |
| `milestonesMs` | Ordered pairs of stage name and cumulative milliseconds from renderer entry, captured on each preview run. |
| `parseHtmlMs`, `buildDomMs`, `computeStylesMs`, `buildTreeMs`, `layoutDocumentMs`, `completeSceneMs` | Intervals from setup through HtmlParsed, DomCreated, StylesComputed, DocumentCreated, LayoutComplete and FullPaintComplete. The last stage finishes drawing commands in the scene. |
| `previewLayoutMs`, `previewPaintMs`, `rasterPreviewMs` | Callback arrival and raster completion timestamps, followed by their difference. The difference already contributes to the surrounding layout interval. |
| `serializeMs`, `restoreMs`, `cacheBytes` | Scene serialization, deserialization including font rebinding, and serialized size. |
| `processWallMs`, `peakRssBytes` | Whole child process including startup and report output. Per-child `wait4` returns peak RSS in bytes on macOS and KiB on Linux. JSON normalizes to bytes and console output uses MiB. |

Compare long and ordinary preview and final timings separately. A fast preview can
still incur whole-chapter parsing or style work. Early callbacks alone cannot prove
that an arbitrary paginated page is stable. These runs exercise generated English
prose, leave OS file caches intact and include host allocations. Device startup,
large real books, disk cache hits and interactive page turns need separate runs.

## Flow page latency and retained paint

Run on macOS or Linux with tests, examples, HTML, text and bidi enabled.
Keep a copy of an earlier Release renderer for the optional comparison.

~~~sh
python3 conformance/benchmarks/first_page.py build-reference/examples/reader-render
python3 conformance/benchmarks/first_page.py build-reference/examples/reader-render \
  --before /path/to/prior/reader-render --output first-page.json
python3 conformance/benchmarks/stream.py build-reference/book-core/book_core_flow_test --output stream.json
~~~

Each measured mode gets one warmup and 20 fresh processes by default.
Both scripts accept `--samples N`. Timings and RSS are observations, with
no hardware-specific thresholds. These synthetic inputs deliberately
exercise repeated words and glyphs. They do not estimate an average library.

The first benchmark fills a page with ten explicit lines and follows it
with a long paragraph. It compares old and new Flow preview times on the
same complete layout, then measures a first-page-only run separately.
It checks the first PNG and full command geometry, including source ranges.
The renderer still parses and styles the chapter. If room for the first
line exists, paragraph optimization and widow rules can require lookahead.

The stream benchmark uses 1600 Japanese paragraphs with the same chapter
and font in both modes. It counts all commands, checks the source node and
offset traversal digest, and records the largest committed command count.
Peak RSS includes model construction, temporary work and page handoff. It
does not include rasterization or a host cache. Times are whole-process
wall times. Native tests separately check page geometry and cancellation.

## CSS cascade and paragraph boxes

~~~sh
python3 conformance/benchmarks/cascade.py build-reference/examples/reader-render
python3 conformance/benchmarks/insets.py build-reference/examples/reader-render
python3 conformance/benchmarks/cascade.py build-reference/examples/reader-render \
  --before /path/to/earlier/reader-render --samples 20 --output cascade.json
~~~

The first check interleaves unrelated selectors with the same declarations.
It exercises the small, sparse and dense paths in both layout engines and
compares their resolved geometry and paint within each engine. The second
covers positive paragraph margins and padding in horizontal and vertical
text, the intersection with sibling and nested floats, column-relative
percentages and continuation after a cold restart.

For the optional timing comparison both builds must support `--first-page`.
The source has 2400 paragraphs and 0, 500 or 2000 extra class selectors.
The class names cycle through 99 values. After an unrecorded warmup each
configuration alternates the earlier and current binaries. Matching time
covers the author stylesheet application stage. Frame time includes parsing,
style resolution, model creation, first-slot layout and rasterization. The
JSON retains timings and peak process RSS for each sample. Dense universal
rules, complex descendant matching and sibling traversal can still be costly.

## Paragraph boxes

Run the native check with a built reference renderer. The optional second
command needs Playwright with Chromium and WebKit installed.

```sh
python3 conformance/benchmarks/boxes.py build-reference/examples/reader-render
node conformance/benchmarks/boxes.cjs boxes-report.json
```

Each row of `boxes.json` contains a name, writing mode, containing direction,
paragraph CSS and three geometric expectations in CSS pixels. They measure
the border box offset from the containing track, its inline extent and the
leading physical inset to the content. Both checks use these expectations
independently. The native test also covers narrow and wide pages, font
changes, float exclusion, column safety, oversize reflow, cache replay,
resume and border painting across page breaks. The browser check compares
continuous layout only. No glyph rasterization is compared across engines.
