# Illustrated XHTML layout checks

[Between the tides](tidepool.xhtml) is an original field journal page with three local SVG illustrations.
Six shorter cases isolate parts of that page. Each uses [Source Serif 4 Regular](../fonts/README.md)
and runs in three configurations. Run the commands below from the ReaderCore root.

| Profile | Viewport in CSS px | Styles |
|---|---|---|
| `wide` | 720 × 960 | Publisher styles |
| `narrow` | 390 × 844 | [Compact layout](narrow.css) with smaller illustrations |
| `large` | 720 × 960 | [Larger body and caption text](large.css) |

## Native checks

```sh
cmake -S . -B build-reference -DCMAKE_BUILD_TYPE=Release -DREADER_CORE_BUILD_EXAMPLES=ON
cmake --build build-reference --target reader-render --parallel 4
python3 conformance/layout/check.py build-reference/examples/reader-render
```

The Python check needs only the standard library and the native executable. It checks
source text, missing glyphs, warnings, overflow, pagination and relationships between
elements within each scene. Every case runs through preview and cache replay. The
same executable, font and input must reproduce the original scene and PNG bytes.

| Case | Expected behavior |
|---|---|
| [float-left](float-left.xhtml) | Text wraps to the right of an image and uses the space below it. |
| [float-right](float-right.xhtml) | Lines avoid the right image and recover the right side after it ends. |
| [float-both](float-both.xhtml) | Both images leave space for text between them. Each releases space below it. |
| [float-clear](float-clear.xhtml) | Cleared paragraphs begin below the corresponding left, right or opposing floats. |
| [inline](inline.xhtml) | Baseline, middle and text-bottom images appear between words without overlap. |
| [caption](caption.xhtml) | The paragraph wraps beside the whole figure, including its caption. |
| [tidepool](tidepool.xhtml) | A captioned left float and a right illustration coexist with headings and body text. |

To render the journal page alone, use

```sh
build-reference/examples/reader-render conformance/layout/tidepool.xhtml \
  --font conformance/fonts/SourceSerif4-Regular.otf --width 720 --height 960 \
  --continuous --output build-reference/tidepool.png --json build-reference/tidepool.json
```

## Optional browser comparisons

The manual [Illustrated layout comparison workflow](../../.github/workflows/layout-comparison.yml)
runs all seven cases in Chromium and WebKit across all three profiles for the
rich engine and both Flow strategies. Download the `illustrated-layout` artifact
and extract it. Open `wide/index.html`, `narrow/index.html` or `large/index.html`
for the rich engine, or the corresponding file under `greedy/` or `optimized/`
for Flow. The [paged EPUB gallery](../illustrated/README.md) and reflow report
are under `illustrated/`. To reproduce on macOS with Node 22, install the tools
outside the repository.

```sh
tools="$(mktemp -d)"
npm install --prefix "$tools" --no-save --ignore-scripts playwright@1.56.1 pngjs@7.0.0
export NODE_PATH="$tools/node_modules"
export PLAYWRIGHT_BROWSERS_PATH="$tools/browsers"
"$tools/node_modules/.bin/playwright" install chromium webkit
for profile in wide narrow large; do
  node conformance/layout/compare.cjs --profile "$profile" \
    --out "build-reference/layout/$profile"
done
```

On a fresh Linux host, Playwright may also need system libraries. The workflow
uses `playwright install --with-deps chromium webkit` there. Dependency setup
requires network access. The fixtures, font and reports work locally.

With no arguments the runner uses `wide` and writes to `build-reference/layout/`.
Keep each profile in its own folder. The CLI also accepts `--exe`, `--font` and
optional case names. For example, `node conformance/layout/compare.cjs --profile narrow --out build-reference/pair float-both caption`
runs two cases. Each folder contains an interactive `index.html`, raw geometry
JSON files and PNGs for all three engines, and a `report.json` with the font
SHA-256, browser versions, failures and diagnostics.

### Comparing Flow paragraph strategies

Leave `--paragraph` unset to use the default rich HTML layout. Specify
`--paragraph greedy` or `--paragraph optimized` to render the same seven inputs
through Flow in continuous mode. Only the native renderer receives this flag.
Both browsers keep the same XHTML, styles, font and viewport.

```sh
for strategy in greedy optimized; do
  dir="build-reference/layout/flow-$strategy"
  for profile in wide narrow large; do
    node conformance/layout/compare.cjs --profile "$profile" --paragraph "$strategy" \
      --out "$dir/$profile"
  done
  node conformance/layout/compare.cjs --selftest --paragraph "$strategy" "$dir/wide" "$dir/narrow"
done
```

Open a profile's `index.html` to see the requested strategy next to ReaderCore.
Its `report.json` records `layoutEngine` and `paragraphStrategy`. The checks
verify the actual engine, strategy, horizontal writing mode and continuous
output in every native report. Inspect `*.core.json` for the per-paragraph
`paragraphStats`. A reported fallback also appears in `diagnostics` with its
paragraph index and reason. Both strategies use the same flow checks below.

## What decides the result

- Browsers load the same font via `@font-face` and decode every local image.
  ReaderCore must return glyphs, zero missing glyphs and no warnings. Browser
  font loading alone cannot establish per-glyph coverage.
- Compare the native non-space words in DOM node and UTF-8 byte order to the
  original words in browser text-node order. These English cases produce one
  visible text run per word. Check left-to-right reading order within each text
  container independently. A caption and the paragraph beside it may start at
  different heights. The checks do not assume a shared line count.
- Match element IDs and image resources, including duplicate uses. Within each
  scene, check that boxes occupy space, content stays inside the scene, text
  avoids images, floats leave room for adjacent text, and cleared paragraphs,
  captions and inline images retain their relationships.
- A content or flow failure goes into `failures` and returns exit code 1 after
  writing the reports. A renderer, font, image decoding or browser execution error
  returns exit code 2. The native check also covers cache replay and pagination.

## Diagnostic measurements

- The `diagnostics` list records line changes, PNG size differences and offsets
  above the original `tolerance` thresholds. These numbers help locate changes.
  None determine success. Geometry covers the whole scene. The screenshots show
  the first viewport, which can omit the bottom of a long document.
- Report the maximum offsets in `maxima`. Flag offsets over 1 CSS px for viewport,
  document extent, anchor and image boxes, and over 2 CSS px for baselines and
  line and word edges. Image offsets are measured per resource in visual order.
- The browser uses `Range` for word bounds and an isolated baseline marker per font
  size. Group runs within 0.5 CSS px into visual rows for diagnostics. Compare rows
  by index and word edges only on rows with matching text. A reflow can therefore
  produce many related notes. These fixtures cover horizontal English text.
- Difference PNGs show the maximum absolute RGBA channel difference for each
  pixel in the shared image area. The reported percentage counts pixels exceeding
  32 out of 255 in any channel. Font rasterization and antialiasing can change it.
  Inspect the three images together when investigating a paint difference.

## Reflow controls

After running all profiles, run
`node conformance/layout/compare.cjs --selftest build-reference/layout/wide build-reference/layout/narrow`.
This checks wide native text against narrow browser text. Different line counts must
be observable and accepted. The check then introduces a missing glyph, a wrong image,
reordered words and an image collision into separate temporary copies. Each defect
must be rejected for its own reason. With `--paragraph`, the self-test also
rejects an unexpected native engine or strategy.
