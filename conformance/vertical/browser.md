# Comparing vertical Japanese layout with Chromium and WebKit

Run from the ReaderCore root with a built reference renderer, Node.js 20+
and Playwright with both browser binaries installed. Playwright must be
resolvable by Node, either locally or through `NODE_PATH`.

```sh
node conformance/vertical/compare.cjs \
  --exe build-reference/examples/reader-render --out /tmp/reader-vertical
```

Open `/tmp/reader-vertical/browser/index.html` to switch between
`vertical-rl` and `vertical-lr`. The entire `browser` directory works
offline. It contains the page, six PNGs and `report.json` with versions,
SHA-256 hashes for the renderer and inputs, measured rectangles, CSS
feature probes and results for each direction.

The script writes two temporary XHTML files that differ only in writing
mode. ReaderCore reads the files directly. A temporary HTTP server on
`127.0.0.1` serves the same bytes and the local Field JP OpenType subset
to both browsers. The browser contexts reject off-origin requests.
All three engines use a 312 × 260 viewport.

## Reading the measurements

Each direction has eight checks. They cover column progression, top-to-bottom
order, one-cell advances for `2026` and `RC` with `text-combine-upright: all`,
the left-to-right order of the year's outer digits, the right and left ruby
positions for 海 and 波, and one-cell advance for `1234` with `digits 4`.
Each reading must overlap its base along the line.

One cell is the distance between the centers of 日 and 付. For each group,
divide the distance between its two neighboring character centers by this
unit and subtract one. An advance within 0.1 cell of one passes. For the
year, the script also compares the first and last glyph centers from the CLI
with the expected order and tests the corresponding DOM ranges separately
in each browser. The images are for visual inspection.

Missing resources, invalid text geometry or a failed ReaderCore check stop
the run. Browser differences are recorded individually. `unsupported` means
`CSS.supports` rejected a declaration. `range` means a character range had
zero extent inside a group whose advance was correct.

With Playwright 1.56.1, Chromium 141.0.7390.37 and WebKit 26.0 both
placed the two `all` groups in one cell each, advanced the three columns
as expected and placed both readings on the expected sides. Both rejected
`digits 4` and used about 2.22 cells for the ticket number. ReaderCore used
one. WebKit also returned an empty range for the final digit of the year
in both directions, so its character order needs visual inspection.
These observations apply to this fixture and these builds.

For longer passages, page boundaries and source selections, see the
[Seaside Station reflow sweep](reflow.md).
