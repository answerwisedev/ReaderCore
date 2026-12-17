# The Lantern Walk

This offline EPUB 3 exercises horizontal Flow with original prose and three new
SVG illustrations. It also packages the seven existing [shore layouts](../layout/README.md).
The same Source Serif 4 Regular font is embedded throughout, with its complete
[license](../fonts/LICENSE-SourceSerif.md) in the navigation document. All graphics
are local. No installed system font or external book is needed.

## Reproduce

From the ReaderCore root, use Python 3.9 or later with the standard library and
a build of the example renderer.

```sh
python3 conformance/illustrated/check.py build-reference/examples/reader-render --out /tmp/illustrated
```

Open `/tmp/illustrated/index.html` directly in a browser. The gallery lets you
switch chapters and strategies, jump to the page containing an anchor,
highlight either the cross-page paragraph or just the caption and open
the original PNGs. It reads no remote resources. The result folder
includes the EPUB, scene JSON, the first-page
previews and all publisher-style pages. Run without `--out` for a temporary
offline check. Add `--case logbook` to isolate the lighthouse story.

To show the first page side by side with a build that deferred the
paragraph along with the illustration, supply that executable with
`--before`. The optional comparison renders the same EPUB with the same
font and both strategies, verifies source node equivalence and records
both executable hashes. The baseline must support the reference CLI's
Flow checkpoints and JSON reports.

```sh
python3 conformance/illustrated/check.py build-reference/examples/reader-render \
  --before /path/to/older/reader-render --out /tmp/illustrated
```

To regenerate only the publication and validate it independently, run

```sh
python3 conformance/illustrated/publication.py /tmp/illustrated/books
epubcheck /tmp/illustrated/books/lantern-walk.epub
```

The package uses a content-derived identifier and fixed ZIP timestamps, order
and permissions. The test checks that two builds are byte-identical. This
edition passed EPUBCheck 5.4.0 with zero errors and warnings. The test does
not download or run EPUBCheck.

## What the checks cover

Both `--paragraph greedy` and `--paragraph optimized` run on every chapter.
The checks use UTF-8 source intervals, CSS margins, page source ranges, image
bounds and actual text geometry. They avoid platform-specific pixel goldens.

| Spine | Input | Main observation |
| --- | --- | --- |
| 1 | [The Lantern Walk](logbook.xhtml) | At 480 × 560 the image alone fits under the opening paragraph. The figure and its multiline caption move together to the top of page two. The next paragraph starts on page one and wraps beside them on page two. |
| 2–3 | [Left](../layout/float-left.xhtml) and [right](../layout/float-right.xhtml) floats | Lines leave a gutter beside the illustration and reclaim the available width below it. |
| 4 | [Opposing floats](../layout/float-both.xhtml) | The two pictures have different heights and share a vertical interval. Both sides become available again. |
| 5 | [Clear](../layout/float-clear.xhtml) | Left, right and both clearances include the bottom margin. |
| 6 | [Caption](../layout/caption.xhtml) | Adjacent lines avoid the whole figure, including its wrapped caption. |
| 7 | [Inline pictures](../layout/inline.xhtml) | Baseline, middle and text-bottom alignment put the repeated image between words. |
| 8 | [Between the tides](../layout/tidepool.xhtml) | A floating issue number, inline emblem, captioned figure, heading and second illustration share the chapter. |

The last seven inputs run with publisher styles at 720 × 960, then with
[compact styles](../layout/narrow.css) at 390 × 844 and
[large type](../layout/large.css) at 720 × 960. Alternate styles are checked
during the run. The gallery shows publisher styles.

In the story, the leading lines of `#survey` take the available width on
the first page. The continuation leaves room for the left float, including
the caption and its bottom margin. The remaining lines reclaim the full
width on the second page. The gallery reports the three line counts and
the copied chapter size. At 390 × 660 the figure fits on the first page
and later pages must start at the original left margin. A right float starts
the next paragraph, followed by an inline wind symbol and a second use of the headland
illustration at a smaller size. The checks ensure that each image is present
on its intended page and that its painted region contains more than a flat
background. This is a paint smoke test. It does not compare artwork pixel by
pixel with another renderer.

A selection within `#survey` crosses a page edge. It must cover the selected
words without highlighting the figure, and keep the same UTF-8 endpoints
through page turns, a 390 × 660 reflow, continuous reading, switching paragraph
strategy and opening the standalone XHTML. Selecting just the caption must
leave the adjacent prose untouched. Copying the entire chapter must preserve
the original XML order, even though the start of the survey is painted a
page before the preceding caption.

Each text node is checked against its original UTF-8 ranges in paint order.
The checks then follow the source nodes for the prose and captions independently,
verify contiguous page slices, and locate the first visible line of each
named block. These assertions cover the reference renderer. Application-level
sync is outside their scope.

Each publisher scene is compared before and after cache replay. The
`--resume` probe reconstructs pagination at every boundary. For every
finite-page run with this option, the check also requires `flowResumes` to
equal the number of pages minus one. Each non-final boundary restores the
checkpoint into a fresh Flow cursor and continues from that cursor. The CLI
compares the completed scene against uninterrupted layout. A preview and a
complete render from the same executable and input must produce identical
first-page PNGs. These cases focus on horizontal prose, a single picture per figure
and optional text captions. They do not cover arbitrary nested floats or
vertical illustration layout.

## Additional page sizes

Run the same eight standalone XHTML chapters with publisher styling, both
strategies and nine page sizes, including landscape, narrow and short pages.

```sh
python3 conformance/illustrated/reflow.py build-reference/examples/reader-render --out /tmp/illustrated/reflow.json
```

Each run checks UTF-8 coverage, reading order within each stream, image
counts, caption ownership, anchors, margins, collisions, cache replay
and every non-final checkpoint.
A short page may contain only a picture. Every page must carry content.
The JSON records observed page and continuation counts along with a digest
of the renderer. `deferredFigures` counts cases where text in the following
named paragraph appears a page before its figure. These values are
measurements for this run. Another screen or font can produce different
page boundaries. The manual [comparison workflow](../../.github/workflows/layout-comparison.yml)
runs this matrix and the gallery check in addition to the regular CTest suite.

## Float and page boundaries

The [barrier checks](barriers.py) generate temporary versions of the
lighthouse chapter. The source book stays unchanged. Each variant runs at
480 × 520 and 480 × 560 with both strategies, cache replay and checkpoint
restoration.

```sh
python3 conformance/illustrated/barriers.py build-reference/examples/reader-render --out /tmp/illustrated/barriers.json
```

- A plain paragraph or one clearing the opposite side can fill space
  before a waiting float. Mirroring the float must also mirror the gutter.
  A smaller second float must wait for the first one.
- Clearing the same side or both sides puts the next paragraph below the
  figure and its bottom margin. A preceding short paragraph can still
  use the open space.
- A forced break starts a new page for the affected body text. A pending
  figure can share the top of that page. A forced break after a paragraph
  keeps the following text on a later page.
- An in-flow figure, a separate block image or a table keeps the following
  paragraph from passing the waiting figure.

## Optional gallery check

With the same Playwright installation as the
[layout comparison](../layout/README.md), export `NODE_PATH` and
`PLAYWRIGHT_BROWSERS_PATH`, then run

```sh
node conformance/illustrated/check_gallery.cjs /tmp/illustrated
```

The script opens the local gallery in Chromium and WebKit at 1320 × 900 and
390 × 844. It verifies chapter selection, both strategies, decoded images,
both selection overlays, the optional first-page comparison, anchor links
and horizontal fit. HTTP and HTTPS requests
are blocked and any external request fails the check. Chromium also uses
offline emulation. WebKit's emulation blocks local file navigation, so it uses
request interception alone. This checks gallery functionality. Cross-engine
comparisons of layout itself are in the separate layout suite.
