# Field Cards

Field Cards is a two-chapter EPUB 3 for testing footnotes in horizontal Flow.
The English prose is original. The book embeds the repository's unmodified
Source Serif 4 Regular and its complete [license](../fonts/LICENSE-SourceSerif.md).
The builder checks the font digest, derives a publication identifier from
the book contents and fixes ZIP order, timestamps and permissions.

## Run offline

From the ReaderCore root with Python 3.9 or later, the native checks need
only the standard library and the reference renderer.

```sh
python3 conformance/footnotes/check.py build-reference/examples/reader-render
python3 conformance/footnotes/check.py build-reference/examples/reader-render --out /tmp/field-cards
```

The first command uses a temporary directory. The second keeps the EPUB,
a local gallery, the scene reports, first-page previews and all page images.
Open `/tmp/field-cards/index.html` directly in a browser. Click a reference
in the page image to find the note. The links marked *Return* and *Back*
follow the book's own destinations. The separate return button takes you
back to the point you clicked, including a repeated reference.

The gallery adds underlined buttons over the renderer's link rectangles.
Its destination outlines use the reported anchor bounds. Use the original
image links to see the unmodified renderer output. The continuous view
uses one tall render at the same width. The test first verifies the actual
small viewport and checks that the taller viewport preserves all text,
links, anchors and highlights.

To generate the publication alone and validate it separately, run

```sh
python3 conformance/footnotes/publication.py /tmp/field-cards/books
epubcheck /tmp/field-cards/books/field-cards.epub
```

This edition passed EPUBCheck 5.4.0 without errors or warnings. The native
checks compare two builds byte for byte and never download EPUBCheck.

## Cases

| Chapter | Source and expected behavior |
| --- | --- |
| [The Cabinet of Greens](index-cards.xhtml) | The first note uses EPUB semantics and the second uses ARIA roles. Both have direct text and an ordinary return link. The third reference points to the first target. Its destination must appear only once, on the page containing the first reference. |
| [The Rain Book](rain-book.xhtml) | A seven-paragraph note begins near the start of the chapter. It continues on consecutive pages at complete line boundaries and ends with a link to the original reference. The title and opening must stay together at the main sizes. Each paragraph retains its own anchor. |

Both chapters run with `--paragraph greedy` and `--paragraph optimized` at
360 × 420, 480 × 560 and 720 × 640. Both paginated and continuous layouts
are checked. Use `--case index-cards` or `--case rain-book` for a single
chapter.

- The checks match painted text and glyph source intervals to the original
  UTF-8 nodes. They test CSS page padding, line order, source coverage,
  overlap, note placement, continuation and click destinations. They use
  geometry and source text without pixel goldens or fixed page counts.
- In paginated Flow the notes already occupy their final page positions.
  For these samples `footnotesInFlow` is true and `pages[].footnotes` is
  zero. The latter counts additional fragments created by the page slicer.
  In continuous mode `footnotesInFlow` is false. The test checks source
  order in the continuous scene, including the original locations of the
  asides. The auxiliary page list does not define the scrolling viewport.
- The full preview text on each note anchor must include the return link
  label. Multi-paragraph notes must preserve paragraph boundaries. Forward
  links carry footnote semantics. Ordinary return links point to the original
  inline anchors.
- The first note in each chapter is selected in full. The saved quote
  must recover its original UTF-8 endpoints, text and highlighting after
  page turns, reflow, switching strategies, switching to continuous mode
  and opening the standalone XHTML. A second selection covers the complete
  chapter. Copy must preserve the original DOM order even when a page
  shows a note ahead of later body paragraphs.
- Cache replay and first-page publication must produce the same completed
  scene as a fresh run. Each non-final Flow boundary is restored into a
  fresh cursor by `--resume`. Pagination resumes are also counted for
  every page. A single-page chapter needs no Flow continuation.

The fixtures cover local references from ordinary body paragraphs to
top-level asides in the same chapter. They do not exercise cross-chapter
footnotes, vertical writing, nested notes, superscript styling or citations
inside tables or figures.

## Mixed Chinese and English

The original [Tide Notebook](../experiments/README.md) contains a short
explanation and a long letter. Run the following check to save its EPUB
and sample pages at four settings.

```sh
python3 conformance/footnotes/coast_reflow.py build-reference/examples/reader-render --out /tmp/field-cards/coast.json --samples /tmp/field-cards/coast
```

Open `/tmp/field-cards/coast/index.html` to compare two styles side by side.
The matrix uses six viewport sizes, publisher styling, 16 and 28 CSS pixel
reader settings, a custom dark stylesheet and both line breakers. It follows
a saved quote inside the letter across all 48 layouts. The chapter must
keep the same source bytes, valid glyph ranges, aligned references and
non-overlapping body and notes. The page number can change.

## Captions alongside continued notes

The [float sweep](float_reflow.py) adds a captioned lighthouse to copies of
Tide Notebook. Each copy receives its own content-derived identifier. The
original EPUB remains unchanged. Run it with

```sh
python3 conformance/footnotes/float_reflow.py build-reference/examples/reader-render --out /tmp/field-cards/floats.json --samples /tmp/field-cards/floats
```

Three source positions, two float sides, six page sizes and both line
breakers exercise 72 layouts. The sweep verifies original text and glyph
coverage, caption ownership, image aspect ratio, exclusion margins, fresh
checkpoint restores and saved selections in the long note. In the short
landscape fixture the lighthouse and body must be visible during the
continued letter. A letter that monopolizes every sheet until its last
line fails this check. Different devices may wrap and paginate differently.
Open `/tmp/field-cards/floats/index.html` to compare the left and right
versions in portrait or landscape. The gallery contains all pages of the
selected chapters, their modified EPUBs and links to the original PNGs.

## Optional stress and browser checks

```sh
python3 conformance/footnotes/sweep.py build-reference/examples/reader-render --out /tmp/field-cards/field-cards-sweep.json
node conformance/footnotes/check_gallery.cjs /tmp/field-cards
```

The viewport sweep uses 24 seeded sizes plus 12 heights at width 480.
Each combination of chapter, size and strategy checks the paginated scene,
cache replay, every checkpoint and the full-chapter quote. Its JSON records
the exact sizes, source endpoints, reference pages, note pages and hashes.

The gallery smoke test needs Node.js, Playwright, Chromium and WebKit
already installed. It rejects network requests, decodes every page and
selection image, checks the exposed link bounds and tests real jumps,
backlinks and return-to-click behavior at desktop and phone widths.

## First-page measurements

Run this optional probe on macOS or Linux with a Release build.

```sh
python3 conformance/footnotes/latency.py build-reference/examples/reader-render --samples 20 --out /tmp/field-cards/latency.json
```

The probe repeats the middle paragraphs of the body or note ten times
without duplicating the title, citation or return link. It runs one warmup
per input, rotates launch order and reports the median and P95. Each launch
starts a new native process. `previewPaintMs` is cumulative through the first
confirmed raster, including open and layout. `prepareFirstMs` measures the
interval from a styled document to the first confirmed scene. Peak RSS
covers the whole process, including the completed chapter. Compare results
only on an equivalent host and build. The test checks preview stability,
source coverage and missing glyphs. It imposes no timing threshold.
