# Two Lights on the Plate

In this original observing note, an archivist measures a faint spot on a
glass plate and scans the plate again after a quarter turn. The calculations
connect the pixel coordinates, angular separation, rotation matrix and
measurement error. The [source chapter](field.xhtml) contains four inline
and four display expressions written in Presentation MathML.

## Reproduce the check

Run from the ReaderCore root with Python 3.9+ and a built reference renderer.
The tests use the standard library and local files.

```sh
python3 conformance/math/check.py build-reference/examples/reader-render \
  --out /tmp/reader-math
```

The `speech` section in `report.json` covers horizontal text and both
vertical progressions. For each page the check matches every spoken formula
to its MathML alternative, source range and page-local highlight bounds.
The reference viewer below shows the horizontal layouts.

Open `/tmp/reader-math/index.html` directly from disk. Keep the directory
together. The Chinese and English viewer lets you click an expression,
switch type size or page shape and follow the same expression into its new
column and page. The inset enlarges a crop of the rendered PNG. The English
descriptions come from the author's `alttext` attributes. Arrow keys turn pages.

To verify the generated viewer, use Node.js 20+ with Playwright and its
Chromium and WebKit binaries installed. CI uses Playwright 1.56.1. If the
package lives outside the repository, set `NODE_PATH` to the directory
containing the `playwright` package.

```sh
node conformance/math/check_gallery.cjs /tmp/reader-math
```

This opens the local HTML in both browsers at widths of 1240, 390 and
320 CSS pixels. For each language it follows all eight formulas through
all eight illustrated layouts. It checks the focus boxes and enlarged
crops against the page coordinates in the report. It also walks the page
images, exercises keyboard navigation, verifies the EPUB hash and rejects
external links and network requests. It does not require a web server.

The directory also contains `two-lights.epub`, `report.json` and the pages
rendered with optimized paragraph breaking. Without `--out` all checks still
run in a temporary directory. To build only the book and optionally validate
it with an installed EPUBCheck, use the following commands.

```sh
python3 conformance/math/publication.py /tmp/reader-math
java -jar /path/to/epubcheck.jar /tmp/reader-math/two-lights.epub
```

The EPUB has one spine item with the `mathml` manifest property. Its
content-derived identifier, resource order and ZIP metadata are deterministic.
The builder embeds [Source Serif 4](../fonts/LICENSE-SourceSerif.md) for
the text and [Noto Sans Math](fonts/README.md) for the expressions. It
checks both font hashes and the presence of MATH constants and variants.
The navigation document includes both license notices.

## What the test measures

The 16 layouts combine four viewports, two type settings and greedy or
optimized paragraph breaking. The sizes are 320 × 480, 390 × 640, 568 × 320
and 900 × 560. The last uses two balanced columns with a 24 px gap. Publisher
styles use 19 px body type. Reader mode uses 26 px and changes the insets.
The reference CLI defaults to 20 px when `--mode reader` is used without
`--font-size`. The gallery explicitly selects 26 px to make the reflow
easier to inspect.

* Each reported expression must match the XML preorder, parent indices,
  alternative text, embedded font and source commands. Its anchor and all
  operands must stay in one column. The test checks script placement, inline
  baselines, centered display equations, fraction rules, radical coverage,
  matrix columns and stretched parentheses. Increasing the type size must
  grow every expression in both dimensions.
* Every run checks cache replay, the first-page preview, physical page
  restoration and a fresh page cursor at each non-final content boundary.
  The first-page image and geometry must agree with a cold render of the
  same layout. Page counts may change with line breaking.
* Six saved quotes cover the chapter, prose with an inline multiplication,
  part of a decimal, the matrix, a denominator and following text, and the
  nested radical. Each must retain its original UTF-8 endpoints and highlight
  only the selected text. These are literal DOM strings. For instance,
  fraction operands follow each other in source order. Painted bars and
  generated radical signs contribute no source bytes.
* The optimized runs paint every page. The probes look for teal ink in
  each advancing glyph interval and along the interior of each rule.
  Results describe the geometry of this fixture. They do not measure
  general MathML support or compare raster output between devices.

The JSON includes SHA-256 hashes of the executable and book, aggregate
counts, saved ranges and one record per layout. Formula page and column
numbers are one-based. Rectangles in those records are relative to each
rendered page, so the viewer can place the same focus box at any zoom level.
