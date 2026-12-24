# Conformance cases

## What must be consistent

A reader can reflow for the available space, display density, typography, script,
accessibility preferences and chosen fonts. Preserve the publication text, its
logical reading order, source ranges and the relationship of each image, caption,
note and reference to the surrounding text. Selection and reading position must
survive reflow. Use the destination layout to compute their screen geometry.

Different line counts, page boundaries, glyph positions and rasterization on
different devices are expected. Never tune a platform offset, font size, scale
or line break to match a screenshot. Investigate differences by tracing source
ranges, style and font selection, line construction, pagination and painting.
A browser comparison is useful evidence for CSS behavior. Pixel differences
alone do not establish a defect.

For a fixed executable, viewport, font bytes, style and document, replaying the
same completed scene must preserve its output. Local preview/replay checks are
for determinism within that run. Do not use those PNGs as device baselines.

## Rendering

The [reference renderer](../examples/render/README.md) runs on the host. The
native checks are registered in CTest when tests and examples are enabled.

| Suite | What it checks |
|---|---|
| [M0 migration](../docs/M0_BASELINE_zh.md) | Pinned layout cases, forced engine comparisons, reader routing and deterministic resume checks. Optional local EPUB and WPT runs. |
| [Illustrated pages](layout/README.md) | Left and right floats, clear, inline images, captions and a journal page. Optional Chromium and WebKit comparison. |
| [Illustrated EPUB](illustrated/README.md) | Deferred figures, cross-page wrapping, clearance, source positions and cold resumes after reflow. Includes an offline gallery and a nine-size stress test. |
| [Tables](tables/README.md) | Automatic and fixed column widths, merged cells, repeated headings, split rows, early pages, copy and interrupted layout. |
| [Footnotes](footnotes/README.md) | Local citations, page-bottom fragments, competing floats, return links, full-chapter copy, source anchors after changing type size and continuous reading. |
| [Headings](headings/README.md) | Titles with the opening line of prose, intervening floats, captions, notes, short viewports and vertical text. |
| [Page columns](columns/README.md) | Responsive columns, source boundaries, balanced pages, continued notes, repeated headers, vertical bands and selections. |
| [Nested blocks](nested/README.md) | Containing widths, margins, interrupted borders, floats and anchors in nested chapters. |
| [Vertical notes](vertical/notes.py) | Citation placement, long notes, backlinks, continuous reflow, UTF-8 mapping and quote recovery. |
| [Vertical typography](vertical/README.md) | Inline horizontal dates, contextual punctuation, paired ruby, partial highlights and a comparison with Chromium and WebKit. |
| [MathML](math/README.md) | Inline and display equations, scripts, fractions, roots, matrix geometry, source selections, OpenType MATH and browser comparisons. Includes an [offline EPUB viewer](math/field.md). |
| [Physical pages](sides/README.md) | EPUB progression, recto and verso openings, left and right pages, blank spacers and spread composition. |
| [Fixed-layout EPUB](fixed/README.md) | XHTML and SVG viewports, panoramic spreads, letterboxing, link targets and selections across documents. |
| [EPUB navigation](navigation/README.md) | Locate the same print marker, chapter and subsection after changing font size or switching between reflow and fixed pages. |
| [Reading order](reading/README.md) | Check multilingual speech, notes, ruby and illustration labels against the original XHTML and highlight each visible passage. |
| [Media overlays](overlays/README.md) | Bind SMIL clips to XHTML and SVG targets, seek an actual MP3, follow a passage across a page break and change text size during playback. |
| [Multilingual](multilingual/README.md) | Chinese punctuation, mixed scripts, Arabic numbers, ruby and nested languages. |
| [Typography](typography/README.md) | Six-language hyphenation, word spacing, alternative line breaks, Arabic joining, mixed-direction selection and quote recovery. |
| [Publication](publication/README.md) | Checks for justification, page breaks, repeated table headers, notes, SVG plates, simple inline fractions and annotations after reflow. |
| [EPUB](books/README.md) | Build the same local book twice and exercise each spine item. |
| [Experimental EPUBs](experiments/README.md) | Japanese vertical text, selectable ruby, page checkpoints, resource changes, cross-page notes, captions and two-page spreads. |
| [Performance](benchmarks/README.md) | A chapter with an unchanged prefix and ten times as many paragraphs. |

## sync/record-merge

Three-way merge of one reading-sync record (acknowledged base, local value, remote value).

| File | Purpose |
|---|---|
| `record-merge.cases.json` | Inputs. Edit this to add cases. |
| `record-merge.expected.json` | Generated. Reference results (Android) plus every known, per-platform divergence. |
| `check.cjs`, `check.py` | Shared checkers (JavaScript platforms, iOS host script). |
| `update-expected.py` | Regenerates the expected file from each platform's actual outputs. |

Platform runners:

| Platform | Command |
|---|---|
| Android | `./gradlew :app:testDebugUnitTest --tests '*SyncRecordConformanceTest'` |
| iOS | `Scripts/test-sync-conformance.sh <simulator UDID>` (after a Debug simulator build) |
| HarmonyOS | `node tools/test-sync-conformance.cjs` |
| Web | `node --test tests/sync-conformance.test.mjs` |

Each runner can write its raw outputs instead of checking (`READER_CONFORMANCE_ACTUAL=<file>`
for Android/Web, `--actual <file>` for iOS/HarmonyOS). After a deliberate behavior change,
collect all four and run:

```sh
python3 update-expected.py --reference android android=a.json ios=i.json harmony=h.json web=w.json
```

A divergence entry is a recorded fact about current behavior, not an endorsement. Resolve it
by aligning the platform (or, after agreement, the reference) and regenerating.
