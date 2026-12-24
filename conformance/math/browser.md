# Comparing inline MathML with Chromium and WebKit

Run from the ReaderCore root with Node.js 20+, a built reference renderer
and Playwright's Chromium and WebKit binaries. The following setup keeps
the Node packages in a temporary directory.

```sh
deps=$(mktemp -d)
npm install --prefix "$deps" playwright@1.56.1 pngjs@7.0.0
"$deps/node_modules/.bin/playwright" install chromium webkit
NODE_PATH="$deps/node_modules" node conformance/math/compare.cjs \
  --exe build-reference/examples/reader-render --out /tmp/reader-math
```

Open `/tmp/reader-math/browser/index.html` and toggle the text baselines.
The directory works offline and includes the three PNGs and `report.json`.
The report records the renderer and input SHA-256 digests, browser versions,
role rectangles, text origins, baseline measurements and ink checks.

[compare.cjs](compare.cjs) generates one XHTML page containing four formulas
and the adjacent text labels A through D. ReaderCore reads the files directly
using ReaderCore with greedy line breaking. A temporary loopback server sends
identical XHTML and [Noto Sans Math](fonts/README.md) bytes to each browser.
The viewport is 316 × 448 CSS pixels at 1× and the body font size is 32 px.
Browser contexts reject off-origin requests. The script verifies the font
response digest, loaded face and computed family. Browsers can still choose
fallbacks for individual glyphs. ReaderCore must report the embedded face,
a MATH table and zero missing glyphs.

## Checks

| Formula | Required relationship |
| --- | --- |
| A · Joint scripts | Both scripts follow the base and overlap horizontally. The superscript sits above the subscript, with the base center between their centers. |
| B · Fraction | The numerator and denominator overlap horizontally and leave room for a visible dividing line. |
| C · Square root | The radical has ink to the left spanning the operand's center height and a visible overbar above the operand. |
| D · Matrix | A two-by-two grid has distinct rows, aligned columns and enclosing fences that span both row centers. |

Each engine must preserve the exact ordered MathML tree, leaf text,
inline mode and alternative text. All role boxes must have positive area
inside the viewport. Expressions must occupy separate lines. In ReaderCore,
the check also walks the command ranges and validates each leaf's original
UTF-8 byte range and increasing text node ID. The generated radical sign
must use node zero and an empty source range.

The browser probe compares a zero-size MathML `mspace` baseline with the
baseline of an adjacent empty HTML inline block in an invisible copy.
It checks that the copy preserves the formula's dimensions. ReaderCore
reports the formula baseline, the first variable's paint baseline and the
adjacent label's text baseline. The 0.05 px tolerance covers rounding within
each engine. Positions and line heights may differ between engines.

Ink is measured within each engine's own rectangles. At least one pixel
with alpha ≥ 128 and green < 185 must occur in every leaf and expression.
Both rules need a horizontal run spanning at least half their respective
fraction or operand width. The checks detect missing paint without comparing
screenshots pixel by pixel. The images remain useful for inspecting glyph
outlines and spacing.

A failed check in any engine makes the command exit unsuccessfully.
In one Playwright 1.56.1 run with Chromium 141.0.7390.37 and WebKit 26.0
all twelve formula checks passed. The fraction's height was 41.3 px in
ReaderCore, 41.2 px in Chromium and 60.4 px in WebKit. These measurements
describe this sample only. The separate [publication test](check.py) covers
longer material and pagination.
