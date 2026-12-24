# The Bell in the Fog

This two-chapter EPUB 3 exercises tables in horizontal text. The first
chapter is an original [tide ledger](watch.xhtml) with an illustrated
[bell buoy](assets/buoy.svg), narrative before and after the table, two
column spans and two measurements taken at the same time. A long entry
about the sound of the bell can occupy several pages. The second chapter
uses the existing [daily log](../publication/table.xhtml) with 18 short rows.

The book embeds the repository's unmodified Source Serif 4 Regular and
its complete [license](../fonts/LICENSE-SourceSerif.md). The builder
verifies the font digest, derives a publication identifier from the content
and fixes the ZIP order, metadata and timestamps. Each check builds the
book twice and compares the resulting bytes.

## Reproduce

Run from the ReaderCore root with Python 3.9 or later. The native checks
need only the Python standard library and the reference renderer.

```sh
python3 conformance/tables/check.py build-reference/examples/reader-render
python3 conformance/tables/check.py build-reference/examples/reader-render --out /tmp/ledger
```

The first command uses a temporary directory. The second writes the EPUB,
first-page previews, page images with and without the selection, JSON
scenes and a [local gallery](gallery.py). Open `/tmp/ledger/index.html`
directly in a browser. Switch chapters, viewport sizes and paragraph
strategies, jump to the long entry and show the full-table selection.
The expandable sections expose the copied text and both sides of the
split time cell. No server or network connection is needed. Use
`--case watch` or `--case table` to run one chapter.

To build just the book and check it independently, run

```sh
python3 conformance/tables/publication.py /tmp/ledger/books
epubcheck /tmp/ledger/books/north-bank-ledger.epub
```

This edition passed EPUBCheck 5.4.0 with no errors or warnings. The native
checks do not fetch or invoke EPUBCheck. An optional gallery smoke test
uses Node.js with Playwright, Chromium and WebKit already installed.

```sh
node conformance/tables/check_gallery.cjs /tmp/ledger
```

It opens the file at desktop and phone widths, rejects network requests,
switches through every layout, decodes the page images, checks copy text
and links, and detects horizontal overflow.

## What to inspect

| Case | Expected behavior |
| --- | --- |
| Short rows | Each stays on one page. The original header shares a page with data. Only pages continuing the table receive another header. |
| Long entry | At 360 × 420 and 480 × 560 the story continues across consecutive pages. Its time and tide appear once, on the page where the story begins. At 720 × 640 it can fit on a single page. |
| Merged columns | The morning band covers all three columns. The relief label spans just the first two. Time remains centered and tide readings align on the right. |
| Merged rows | At 480 × 448 the two readings at 05:30 span a page edge. On the following page the inner gauge remains in the tide column and the shared time is absent. The long entry starts in the available space after the 06:00 row. The gallery links to both pages under the separate rowspan check. |
| Anchors and copy | Every named element begins on its first visible page. Each additional header has node and byte offsets zero. Selecting the whole table leaves these generated headers unhighlighted. |

The two chapters run at all three main sizes with both `--paragraph greedy`
and `--paragraph optimized`. Both strategies also run the 480 × 448 rowspan
check for the ledger. `report.json` records actual page numbers, source
selection, book and executable hashes. There are no fixed page counts
or pixel goldens. The assertions use page ranges, non-overlapping text
and image boxes, column boundaries and the original UTF-8 glyph intervals.
Inspect the images for the band colors, rules and continuation backgrounds.

The renderer publishes an early first-page preview. The completed text,
image, anchor and page geometry after cache replay must match a fresh run.
Every `--resume` run must restore pagination on all pages and the ReaderCore
cursor at each non-final boundary. The full-table text quote is captured
once per chapter. It must resolve to identical text and UTF-8 endpoints
after a page turn, a viewport change, a strategy switch and opening the
standalone XHTML. Copy preserves whitespace in the source. Adjacent cells
can have no separator when the original markup contains none.

These fixtures use left-to-right English, normal whitespace, a single
header row and plain text cells. They do not exercise nested tables,
links or footnotes inside cells, complex inline content, vertical writing
or bidirectional tables.

## Additional generated cases

To vary the ledger's page edges more finely, run the optional
[viewport sweep](watch_check.py). It tests 60 seeded sizes plus 14
heights at width 480 under both strategies. The JSON reports each size
and strategy, the renderer arguments and the actual page, header and
checkpoint counts. It exercises source and geometry invariants. The
primary check above covers quote replay.

```sh
python3 conformance/tables/watch_check.py build-reference/examples/reader-render --out /tmp/ledger/watch-check.json
```

Run the independent [reflow matrix](reflow.py) to vary automatic and
fixed table layout, top/middle/bottom alignment, the side of a spanning
cell, viewport size and paragraph strategy.

```sh
python3 conformance/tables/reflow.py build-reference/examples/reader-render --out /tmp/ledger/reflow.json
```

The generated chapters contain two tables, a two-row header, uneven
line heights, empty cells and multiple long entries. They check source
coverage, anchors, page progress, repeated headings and line geometry
under cache replay and checkpoint restoration. The output JSON is
optional. These cases run separately from the EPUB gallery.

## First-page measurements

Use a Release build on Linux or macOS. Keep the machine idle during a timing run.

```sh
python3 conformance/tables/benchmark.py build-reference/examples/reader-render --samples 20 --out /tmp/ledger/benchmark.json
```

The benchmark runs 100 and 1,000 rows under both fixed and automatic column
sizing. It rotates the order after one warmup per input and reports all
observations with P50 and P95 summaries. The first paint measurement starts
at the CLI's input-open stage and ends after drawing the preview. It includes
document parsing, style resolution and the initial layout work. Peak RSS
covers the entire renderer process, including writing the complete JSON.
Times depend on the host. The test also checks first-page replay and the
entire original table text. The fixed grid has an unchanged opening page
when the tail grows. An automatic grid can depend on all of the content.

## Browser comparison

Use the optional Playwright and pngjs installation described in the
[illustration comparison](../layout/README.md), then run

```sh
node conformance/tables/compare.cjs --exe build-reference/examples/reader-render --out /tmp/ledger/browser
```

Open `/tmp/ledger/browser/index.html`. Compare both chapters in continuous
ReaderCore at widths 360, 480 and 720 against Chromium and WebKit. The suite
checks the document's own source, reading order, bounds, columns, spans
and interaction with surrounding content in each layout. The gallery
includes line counts, coordinate differences and the proportion of
pixels differing by more than 32 in any RGB channel. Those differences
are diagnostic only. Nine deliberately damaged scenes verify that the
checks detect missing or misplaced content and broken table geometry.

The daily log receives additional measurement IDs in a local copy. The
native controls compare the layout and raster against the original file
using the same renderer and configuration. Another control verifies that
expanding the screenshot area to include the complete chapter preserves
the source commands, images and anchors. See `controls` and `rejected`
in the browser report. The manual [comparison workflow](../../.github/workflows/layout-comparison.yml)
also runs the EPUB checks, viewport sweep and generated reflow matrix.
