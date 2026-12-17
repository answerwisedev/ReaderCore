# Fixed-layout EPUB in ReaderCore, Chromium and WebKit

[The Long Way Home](publication.py) is a six-page illustrated marsh journal.
This comparison uses the same packaged documents, artwork, CSS and embedded
Source Serif 4 font in all three engines. It checks the author's coordinate
system, rendered marks and interactions at 1×.

Run from the ReaderCore root with Python 3, Node.js 20+ and a reference
renderer built with fixed-page support. The temporary installation below
keeps the browser binaries and Node dependencies outside the repository.

```sh
deps=$(mktemp -d)
export NODE_PATH="$deps/node_modules"
export PLAYWRIGHT_BROWSERS_PATH="$deps/browsers"
npm install --prefix "$deps" playwright@1.56.1 pngjs@7.0.0
"$deps/node_modules/.bin/playwright" install chromium webkit
node conformance/fixed/compare.cjs \
  --exe build-reference/examples/reader-render --out /tmp/reader-fixed
```

Open `/tmp/reader-fixed/browser/index.html` locally. Choose a view, toggle
the quote rectangles and hit points, or switch to larger images. The
directory includes the EPUB, twelve original PNGs and `report.json`.
Keep those files together when moving the offline gallery.

## Reading the comparison

The script builds the EPUB once and reads its manifest and spine directly
from the ZIP. ReaderCore opens the archive and chooses its own pages using
the publisher's settings. Playwright supplies the original ZIP entries to
isolated frames through intercepted requests to a synthetic origin.
Unexpected requests fail the run. For each view, the script checks the
SHA-256 of the document, image, stylesheet and font responses against the
packaged bytes. It also records the EPUB, executable and PNG digests.

The outer browser page holds borderless frames at the expected positions.
Each frame gets the original XHTML or SVG document at its own viewport.
These browser runs test document layout inside known page placements.
Only ReaderCore interprets the EPUB spread policy and restores the spread
from each of its spine positions. Browser wrappers add no CSS to the book.

| View | Surface | Checks |
| --- | --- | --- |
| Cover | 480 × 640 | Title selection, background, subtitle link to the west bank. |
| West and east banks | 960 × 640 | Both 480 × 640 documents show the same 960 × 640 SVG at local x positions 0 and −480. The crane, sun and bank continue across the seam. The gold waterline crosses 48 pixels without interruption. Neither seam column has a white gap. |
| Flight chart and notes | 960 × 640 | The SVG viewBox starts at (40, 20). Its compass at (151, 132) lands at (111, 112) in the left page. The hub and needle colors, hit location and neighboring XHTML text are checked. |
| Nightfall | 800 × 480 | The 640 × 480 page is centered. The moon extends 74 pixels past its authored right edge. Its color reaches the last inside pixel while both 80-pixel margins remain white. The point (735, 94) stays outside the page. |

Each XHTML page has one linked phrase and one named text block. The
reference run supplies a point inside the widest link fragment. ReaderCore
must map the display point back to that page and return its link and text
cluster. Both browsers must hit the same link at that point and navigate to
its actual fragment target after a mouse click. The SVG check uses the
compass center instead of a text link.

ReaderCore reports the book font for every text run, zero missing glyphs,
ordered UTF-8 ranges and a cache round trip. The run checks the source
bytes for every fragment, allowing whitespace to collapse at line breaks.
Browsers must load the face and use the family in computed styles.
Individual browser glyphs may still use a fallback face. The five selected
quotes must retain their original text, sit in their respective paragraphs
and contain visible ink against the page background.

Image placements and paragraph origins and widths allow 0.05 CSS px for
rounding. Solid artwork probes allow two steps per color channel. Each
engine uses its own text rectangles. Line endings, glyph antialiasing and
the number of rectangles in a selection can vary. No browser-specific
offsets or screenshot equality thresholds are used. These checks cover
this publication at its authored scale. They do not establish compatibility
with arbitrary fixed-layout EPUBs.

The command exits unsuccessfully on a failed check. A sample run with
Playwright 1.56.1, Chromium 141.0.7390.37 and WebKit 26.0 passed all four
views in all three engines.
