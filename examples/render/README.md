# Render a book page

`reader-render` is a native host for BookCore. It lays out a chapter, draws the
positioned glyphs and images, and can export the geometry behind a selection.
It uses the bundled text engine, FreeType, PlutoVG, LunaSVG and a fixed font.
The [SDK painter](../../book-core/include/book/core/html_renderer.h) also powers the CLI. The CLI host, filesystem access and test fonts stay outside the static libraries.

## First page

Run from the repository root with CMake 3.22.1+, a C++20 toolchain and a
single-configuration generator. No browser, system fonts or network are needed.
This build leaves out ReaderDomain and DictionaryCore.

```sh
cmake -S . -B build-reference -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_EXAMPLES=ON -DREADER_CORE_BUILD_TESTS=ON \
  -DREADER_CORE_BUILD_DOMAIN=OFF -DREADER_CORE_BUILD_DICTIONARY=OFF
cmake --build build-reference --target reader-render --parallel 4
exe=build-reference/examples/reader-render
"$exe" conformance/layout/tidepool.xhtml --highlight "A borrowed house" \
  --output build-reference/page.png --json build-reference/layout.json
ctest --test-dir build-reference -R '^reader_render_' --output-on-failure
```

The checks use Python 3.9+ and the standard library. To skip Python, omit
`READER_CORE_BUILD_TESTS` and the CTest command. With a multi-configuration
generator, use the corresponding configuration subdirectory for the executable.

## Inputs and styles

Pass an HTML or XHTML file, an EPUB file or a directory containing an unpacked
EPUB. The working directory must have space for output. Use separate paths for
input, CSS, font and output files. The default output is `page.png`.

| Option | Behavior |
|---|---|
| `--width W --height H` | Layout in CSS pixels. Defaults to 720 × 960. A reference PNG has one pixel per CSS pixel. |
| `--spine N --page N` | One-based spine item and physical page within it, including intentional blanks. Both default to 1. Standalone documents have one spine item. |
| `--progression DIRECTION` | Set publication order to `ltr` or `rtl`. By default the EPUB spine supplies `page-progression-direction`, with `ltr` as the fallback. |
| `--first-side SIDE` | Assign `left` or `right` to page 1 of this spine item. Defaults to recto, the right page in LTR or the left page in RTL. |
| `--continuous` | Draw the first viewport without paged composition. The JSON still includes the full page map. |
| `--mode publisher` | Preserve publisher styles. This is the default. |
| `--mode reader --font-size N` | Apply a sample user stylesheet with body sizing, leading, padding and width constraints. The default size is 20 CSS pixels. |
| `--mode custom --styles FILE` | Pass a separate user-origin stylesheet to the engine. Specifying only `--styles` also selects custom mode. |
| `--font FILE` | Repeat for the fallback list. Supplying any font replaces the default [Source Serif 4](../../conformance/fonts/README.md). |
| `--first-page` | Commit one Flow content slot and paint only the first physical sheet, which can be blank. Enables automatic writing mode unless overridden. |
| `--preview FILE` | Paint the first physical page for paged Flow or a rich chapter with side constraints. Ordinary rich chapters and continuous mode preview the first viewport. Previews omit highlights. |
| `--paragraph STRATEGY` | Choose `greedy` for line-by-line or `optimized` for bounded paragraph breaking for [Flow](../../conformance/experiments/flow.md). This implies `--writing-mode auto` unless explicitly set. Flow defaults to greedy. |
| `--writing-mode DIRECTION` | Opt into [finite page layout](../../conformance/experiments/flow.md). Use `auto` for author direction or choose `horizontal-tb`, `vertical-rl` or `vertical-lr`. |
| `--columns N` | Request 1–64 columns per page in Flow. Use 0 for automatic sizing. |
| `--column-width PX` | Preferred minimum column width in CSS pixels. Use 0 for automatic sizing. With both count and width, the count sets an upper bound. |
| `--column-gap PX` | Nonnegative gap in CSS pixels. Width and gap accept fractional values such as `18.5`. |
| `--column-fill MODE` | Use `auto` for sequential filling, `balance` for the last page or an explicit page break, or `balance-all` to balance earlier pages as well. |
| `--spread DIRECTION` | For reflowable content, place the chosen page and its successor in a spread. Use `ltr` or `rtl`. The PNG is twice the single-page JSON width. |
| `--fixed-spread POLICY` | Choose `publisher` (default), `single` or `facing` for a fixed-layout EPUB. Width and height specify the entire display. |
| `--hit X Y` | For fixed pages, map a point in the display to a page and its local coordinates. A tap in the outer margin returns null. |
| `--drag X1 Y1 X2 Y2` | Select across the visible fixed pages. Each segment keeps its spine number and source positions. |
| `--resume` | Audit checkpoint restoration against uninterrupted output. Limited to 1,024 pages for the repeated probe. |
| `--fit-plate` | Fit one independent illustration and caption to the viewport. Ambiguous content fails explicitly. Use normal pagination for mixed chapters. |
| `--cache-replay` | Serialize the completed scene, restore it and rebind the fonts before composing a page. The run still pays the initial layout cost. |
| `--json FILE` | Export scene geometry and timings. Read the warning list even if the process succeeds. |
| `--navigation` | Include EPUB navigation and anchor matches in `--json`. Accepts a packaged or unpacked EPUB. |
| `--reading-order` | Add the document's semantic tree, speech sequence and on-screen speech highlights to `--json`. |
| `--media-overlay` | Export EPUB SMIL groups, clips and visible cue highlights to `--json`. Implies `--reading-order`. |
| `--read-footnotes` | Include note bodies in the speech sequence. Requires `--reading-order` or `--media-overlay`. |
| `--read-ruby` | Include ruby annotations along with their bases in the speech sequence. Requires `--reading-order` or `--media-overlay`. |

Styles are reference-host choices. Apps can use the same core user stylesheet
parameter with their own reading controls. The bundled default font is resolved
from the source checkout at build time. Pass explicit fonts when moving the
executable. For a book with embedded multilingual fonts, see the
[EPUB builder](../../conformance/books/README.md).

## Columns within a page

Use `--paragraph greedy` or `--paragraph optimized` to read the publisher's
`column-count`, `column-width`, `column-gap` and `column-fill` on `body`.
Passing any column option selects Flow and replaces count and width as a
pair. Omitted count or width becomes automatic. Omitted gap and fill keep
their CSS settings. For example, specify `--columns 2 --column-gap 18` to
set the gap while keeping a two-column reading preference.

```sh
"$exe" conformance/publication/paragraph.xhtml --width 640 --height 480 \
  --columns 2 --column-gap 24 --column-fill balance --resume --cache-replay \
  --preview build-reference/columns-first.png --output build-reference/columns.png \
  --json build-reference/columns.json
```

Pages fill in reading order. Horizontal RTL starts on the right. With
vertical writing the columns form bands down the page, with the lines in
each band following the writing mode. Local notes use the block end of the
column containing their call. In vertical-rl this is the left edge and in
vertical-lr it is the right edge. A `break-before: column` or
`break-after: column` advances to the next column or to a new page if the
current column is last. Column balancing respects mandatory breaks and
content that must stay together, so column lengths can differ.

`--continuous` uses a single full-width Flow surface. `--spread` puts two
finished pages side by side. Each page retains its own column settings.
The [offline column gallery](../../conformance/columns/README.md) compares
sequential and balanced pages. The [EPUB reflow sweep](../../conformance/columns/reflow.md) checks saved
selections, footnotes and column geometry across 120 layouts.

## Horizontal groups in vertical text

In vertical Flow a short horizontal group can occupy one em of the line,
as in a timetable or date. Apply `text-combine-upright: all` to a short
inline span, or `text-combine-upright: digits 2` through `digits 4` to group
digit runs up to the specified length. Longer runs retain their ordinary
orientation. Horizontal reading keeps the text horizontal at natural width.

```html
<p><span style="text-combine-upright: digits 4">2026</span>年
<span style="text-combine-upright: all">RC</span>線</p>
<ruby style="ruby-position: under">海<rt>うみ</rt>辺<rt>べ</rt></ruby>
```

The two base and reading pairs stay associated. In both vertical directions
`ruby-position: over` puts the reading on the right and `under` on the left.
In horizontal text the reading sits above or below the base. The
[Japanese EPUB sweep](../../conformance/vertical/reflow.md) checks the
transforms, both annotation positions and a selection inside a four-digit year.

## Inline and display math

For a horizontal chapter, select Flow with `--paragraph greedy` or
`--paragraph optimized` to use the [Presentation MathML subset](../../conformance/math/README.md).
This example builds a notebook with embedded Source Serif 4 and Noto Sans
Math, then renders its first page with the publisher’s styles.

```sh
python3 conformance/math/publication.py build-reference/math
"$exe" build-reference/math/two-lights.epub --paragraph optimized \
  --width 390 --height 640 --preview build-reference/math/first.png \
  --resume --cache-replay --output build-reference/math/page.png \
  --json build-reference/math/layout.json
```

The [offline viewer and checks](../../conformance/math/field.md) follow
the same fraction, radical or matrix after a font or column change.
Formulas stay together in horizontal body text. Vertical math and formulas
inside table cells, footnotes, figures or ruby are outside this path.
The default rich layout has its own [simple inline fractions](../../conformance/publication/README.md#inline-fractions).

## Fixed-layout EPUB

```sh
python3 conformance/fixed/publication.py build-reference/fixed
"$exe" build-reference/fixed/the-long-way-home.epub --spine 2 \
  --width 960 --height 640 --hit 315 598 --cache-replay \
  --output build-reference/river.png --json build-reference/river.json
```

The selected spine item determines the layout. A pre-paginated item
retains its authored viewport, even with `--mode reader`. The renderer
fits the entire single page or spread into the display. Use `--spine`
to choose the source document for a quote and keep its number when
restoring the quote. The JSON reports the neighboring views and the
source and display rectangles for each page. The [fixed-layout
examples](../../conformance/fixed/README.md) include single-page,
dual-page and cached output from the same book.

An SVG spine item also has its own canvas through its root `viewBox`.
In a reflowable publication the renderer fits this item as a single
centered page, including when `--fixed-spread facing` is requested.
SVG pages declared pre-paginated follow the book's usual spread rules.

## EPUB navigation

Try the [mixed-layout sample](../../conformance/navigation/README.md) to
compare the same print page marker in eight layouts.

By default, opening a book skips its navigation document. Add
`--navigation` to inspect the three navigation trees alongside the rendered
chapter or fixed spread. This example uses the book built above.

```sh
"$exe" build-reference/fixed/the-long-way-home.epub --spine 2 \
  --width 960 --height 640 --navigation --cache-replay \
  --output build-reference/open.png --json build-reference/navigation.json
```

The JSON object `navigation` contains `toc`, `landmarks` and `pageList` arrays.
Each node has a `title`, token lists `types` and `roles`, and nested `children`.
`resource` is a book-root path and `fragment` is the ID without the initial
`#`. Both are decoded once. Keep them separate since a filename can contain
a literal `#`. A label or an unresolved external link has two null fields.

`spines` lists every one-based spine index for that resource in reading order,
including repeated and non-linear entries. A resource outside the spine has
an empty list. The renderer never picks a destination from ambiguous entries.
The combined limit across all three trees is 1,000,000 spine references.

`matches` only describes documents actually rendered in this run, including
any chosen manifest fallback. Each entry identifies the displayed `spine`.
An empty list means there was no matching document to inspect. In the example
above, the links to spine items 2 and 3 each produce a `start` match.

| `status` | Meaning | `box` |
|---|---|---|
| `start` | The link addresses the document itself. | `null` |
| `anchor` | The scene exposes the requested ID. | First matching rectangle in scene coordinates, with `x`, `y`, `width` and `height`. |
| `missing` | The scene has no anchor for that ID. | `null` |

For rich layout and Flow, anchor coordinates cover the full chapter, even
outside the selected page. Fixed pages use the local author viewport of
each sheet. Use the sheet's scale and destination to map to display pixels.

## Reading order and speech

Use `--reading-order` to inspect what a host can send to its speech engine.
It works with standalone HTML and EPUB, independently of `--navigation`.
The CLI exports text and geometry without synthesizing audio or drawing the
speech highlights onto the PNG.
See the [sample EPUB and native callback](../../conformance/reading/README.md).

```sh
"$exe" conformance/footnotes/index-cards.xhtml --paragraph greedy \
  --reading-order --read-footnotes --resume --cache-replay \
  --output build-reference/cards.png --json build-reference/cards.json
python3 examples/render/test_reading.py "$exe"
```

Rich layout and Flow expose one top-level `readingOrder` for the complete
chapter. A fixed spread has a separate `pages[i].readingOrder` for each
spine item in book order. The field is absent by default and is `null` when
requested for a scene without a semantic tree.

- `nodes` is a preorder traversal. `node` and `parent` are one-based within the
  tree. The document has parent zero. Each record has a `role` such as
  `heading`, `note-reference` or `ruby-text`, the heading `level` (zero
  otherwise), `id`, `language`, `label` and `href`. Text leaves have a half-open
  `start` and `end`, each a pair of DOM text node ID and UTF-8 byte offset.
  Both endpoints are `[0,0]` on other roles. `block` records a CSS block
  boundary and `spaceBefore` records a separate accessible whitespace run.
- `speech` follows the core's reading sequence. By default it skips note
  bodies and ruby annotations. `includeNotes` and `includeRuby` record the
  active preferences. Page markers and backlinks stay out of speech. Each
  step references a semantic `node`. Prepend `separator` to `text` when
  joining steps. The empty string preserves an inline word, a space separates
  words and a newline marks a pause. Each step keeps
  the original, possibly disjoint `ranges` with
  `start` and `end` pairs. Authors' labels can replace visible text. Keep
  these ranges for positioning even when the spoken text differs.
- Each step's `highlights` contains only visible rectangles in **output PNG
  pixels**, already clipped and translated for the chosen viewport or spread.
  An image with an addressable box can have a highlight and no text ranges.
  Off-screen steps and labels without a drawable target have an empty array.
  The semantic tree and speech sequence remain in document order across
  page changes.

## EPUB media overlays

The [interactive sample](../../conformance/overlays/README.md) plays a local
recording against the exported highlights.

Use `--media-overlay` with a packaged or unpacked EPUB to inspect how a
recorded narration follows the text. The renderer opens the selected spine
item's SMIL document on demand. It leaves audio files unopened and the
PNG unchanged. The Python check builds its own small EPUB in a temporary
directory and works offline.

```sh
python3 conformance/overlays/publication.py build-reference/overlays
"$exe" build-reference/overlays/the-night-post.epub --media-overlay --cache-replay \
  --output build-reference/cue.png --json build-reference/cue.json
python3 examples/render/test_overlay.py "$exe"
```

The JSON field is `mediaOverlay` for reflowable chapters and
`pages[i].mediaOverlay` for each fixed page. It is absent by default and
`null` for an unbound spine item. An invalid binding or malformed SMIL
document fails the command.

- `href` is the book-root path of the SMIL document. Its `groups` and
  `cues` arrays use **zero-based** indices. Group zero is the body. Each
  group records its `parent` (null for the body) and the cue interval
  `[first, last)`, including nested sequences. Both groups and cues retain
  `id`, EPUB `types`, and decoded `resource` and `fragment` fields. A group
  without a text reference has null target fields.
- Every cue records a `group` and an `audio` object containing the recording
  `resource` and integer microseconds `beginUs` and `endUs`. A null end means
  the end of the recording. A text-only cue has `audio: null`.
- `mediaOverlay.durationUs` is the total playback duration in microseconds.
  Each cue has its own `startUs` and `durationUs` on that timeline, including
  repeats and cues outside the current chapter. Playback starts at zero even
  if the first clip starts later in its recording. The CLI supplies no text
  timings or decoded recording lengths. The first unknown duration makes
  subsequent start times and the total duration null. Later clips with
  explicit ends retain their own durations.
- `node` is **one-based** in the local `readingOrder.nodes` tree. The
  document itself is node 1. Cues retain SMIL order and repeated targets
  even when a SMIL document spans chapters. A different chapter or missing
  ID gives a null node and empty `ranges` and `highlights`. An off-screen
  target in this chapter retains its source ranges. Only visible highlights
  appear, in output PNG pixels. Speech preferences leave the cue list intact.
- For a standalone SVG, the document cue highlights the canvas. An ID
  on a visible group can highlight that group's projected bounds. Both
  have empty text ranges because the page is a single drawing.

Per document, reading order and media overlays share a 64 MiB encoded JSON
limit and an 8,000,000-operation budget for target subtree nodes, scroll
regions and page fragments. Repeated cues reuse the projection for the same
node. The renderer retains up to 1,000,000 source ranges and visible
rectangles combined for distinct overlay targets.

## Physical pages and spreads

Progression determines how `break-before` and `break-after` resolve `recto`
and `verso`. The values `left` and `right` always request a physical side.
For example, a chapter that starts with `break-before: left` in LTR normally
opens with an empty right page, followed by the first text on page 2. Pass
`--first-side left` if the previous spine item leaves the left side available.
The renderer opens one chapter at a time and cannot infer that parity from
preceding chapters.

The following command places physical page 1 on the left and page 2 on the
right. The preview shows page 1 alone, including a blank if one is required.

```sh
"$exe" conformance/publication/paragraph.xhtml --width 320 --height 360 --paragraph optimized \
  --progression ltr --first-side left --spread ltr --preview build-reference/first.png \
  --output build-reference/spread.png --json build-reference/spread.json
```

`--spread` controls the display order of the two selected pages independently
of the publication's progression and text direction. It preserves blank
halves. Choose `--spread rtl` to put the selected page on the right.
`--continuous` draws the first viewport directly. In continuous Flow the
chapter has no forced side breaks. The rich engine retains a separate page
map in the report even when scrolling.

Flow can preview a leading blank as soon as it commits the first content
slot. Rich layout resolves author page sides after its staged viewport
callback. With a side constraint or an explicit `--progression` or
`--first-side`, the rich preview waits for pagination and reports
`earlyPreview: false`. A blank preview has zero `previewCommands`.

## Save and reopen the second visible occurrence

```sh
"$exe" conformance/publication/repeated.xhtml --width 360 --height 420 \
  --highlight "The water is rising." --occurrence 2 --save-quote build-reference/note.bin \
  --output build-reference/before.png
"$exe" conformance/publication/repeated.xhtml --width 480 --height 540 \
  --mode reader --font-size 26 --load-quote build-reference/note.bin \
  --output build-reference/after.png --json build-reference/after.json --cache-replay
```

Search counts drawable occurrences in chapter order, skipping hidden matches
such as a document title. The first 4096 search results are examined and the
requested occurrence can be 1–1024. Use the same chapter to restore a quote.
Missing and ambiguous targets fail explicitly. An off-page match is reported
in scene coordinates and only its visible portion is painted on the chosen page.

## Reading the report

- `layoutEngine` identifies `litehtml`, `flow` or `plate`. The resolved
  `writingMode` describes layout. Text command `axis` records the paint direction.
- `progression` and `firstSide` report the effective settings. `openingSide`
  records the author request for the first content page. Each physical page
  has a `side` of `left` or `right` and a `logicalSide` of `recto` or `verso`.
  `nextPageSide` records the request at the end of its source interval. The
  value `any` means no side was requested. An inserted `blank` has equal
  `top` and `bottom`, consumes no text, and contributes no paint fragments.
- Flow reports `paragraphStrategy` and one entry per text block in
  `paragraphStats`. Each entry contains `lines`, discretionary `hyphens`,
  examined `candidates` and a `fallback` value. See the
  [paragraph checks](../../conformance/typography/README.md) for interpretation.
  Synthetic hyphens have node zero. Exclude them when reconstructing text.
- Flow's `columns` object gives the resolved `count`, `width`, `gap`,
  `fill` and `reverse` flag. Width and gap follow the inline axis, so in
  vertical writing they are measured along page height. `reverse` indicates
  that the first column occupies the far end of the inline axis. The count
  describes available columns even when the last page only uses some.
- `flowFragments` describes occupied columns in paged Flow. Each entry has
  zero-based `page` and `column` indices in content order. Parity blanks
  consume no content slot. The `x`, `y`, `width` and `height` values are the
  full column box in scene coordinates. `used` measures content and notes
  along the block axis, which runs horizontally when `vertical` is true.
  `begin` and `end` delimit a half-open range in the full scene command list,
  including non-text commands. Continuous mode leaves this array empty.
- In paged Flow, `--resume` opens a fresh cursor at each non-final content boundary
  and verifies that the resulting scene matches uninterrupted layout.
  `flowResumes` excludes parity blanks. `flowCheckpointBytes` is the size
  of the first checkpoint. The independent `resumes` count includes each
  physical page, including blanks and the final cut in the completed scene.
  The [illustrated EPUB](../../conformance/illustrated/README.md)
  exercises these checks with floats, captions and a cross-page selection.
- `footnotesInFlow` means local footnotes have already been placed in the
  display list. In these pages the compositor's `footnotes` count remains
  zero. The `footnote` fields of links and anchors distinguish calls and
  targets from ordinary links. `footnoteText` is the anchor's bounded
  preview. See the [sample EPUB and gallery](../../conformance/footnotes/README.md).
- In Flow, table cells are individual paragraph inputs. Table headings
  repeated on continuation pages are generated text with node and source
  offsets zero. Omit them when recovering the original text. In the page
  report, `headers` counts separate compositor bands used by the rich
  path. Flow paints its headings inside the page. See the
  [table gallery](../../conformance/tables/README.md).
- `text` lists display commands and their font sizes, baselines and UTF-8 DOM
  ranges. Each `command` is a zero-based index into the full display list,
  including non-text commands. The command order is paint order. Logical
  order uses node and byte offset. Each run records a face (`font:N` from the zero-based CLI list or
  `book:path`), direction and glyph tuples
  `[id, sourceBegin, sourceEnd, x, y, xAdvance, yAdvance]`.
- Text with `axis` set to `combined` uses horizontal glyph positions and
  advances in a vertical cell. With `axis` set to `math-stretch`, a taller
  fallback delimiter or radical keeps its natural width. In both cases,
  apply `scaleX` once around the text origin without rotation. A glyph's
  reference position is
  `(originX + scaleX * x, baseline + y)`. Scale the outline along x as
  well. The command box and highlights already use physical coordinates.
  The other axes (`horizontal`, `upright`, `sideways`) have unit `scaleX`.
- `math` lists Flow expressions with `id`, `display`, author `altText`,
  `nodes` and painted `rules`. `mathFont` reports whether the primary face
  supplied OpenType MATH metrics. A `scale` below one means Flow remeasured
  that expression to fit a fresh column. Its positions and glyph sizes
  already include this adjustment.
- Formula nodes are in preorder. `role` names the element and `operand`
  describes its use, such as `numerator` or `denominator`. `parent` is
  one-based within the formula, with zero at the root. Matrix rows and
  cells have one-based `row` or `column` indices where applicable. The
  `start` and `end` pairs refer to source nodes and UTF-8 byte offsets.
  Each box has a baseline and a zero-based, half-open
  `[commandBegin, commandEnd)` range. Rule entries give the fill command
  and its rectangle. Generated
  radical signs have text node zero and add no characters to a selection.
- `anchors`, `links`, `images` and `highlights` are in continuous scene coordinates.
  `selection` preserves selected text and start/end pairs of node and byte offset.
  `pages` describes source intervals. For the selected page, clip to each
  `fragments[].source` and translate to its `destination`. Kinds 0–4 are body,
  repeated header, repeated footer, table edge repair and note.
- `glyphs`, `missingGlyphs`, `warnings` and standard error identify missing
  resources and known unsupported content. `cacheVersion` identifies the
  scene format, currently 35. Rebuild earlier snapshots from the publication.
- `timingsMs` records phase durations. The preview timestamps and `toFrame`
  are cumulative from the start of the render call, before PNG and JSON output.
  `layout` includes the synchronous preview callback when requested.
  `milestonesMs` records staged layout events. `earlyPreview` means the callback
  preceded layout completion. See the [benchmark](../../conformance/benchmarks/README.md)
  for process wall time, peak memory and repeated samples.

## Scope

The host renders one reflowable HTML spine item. It does not execute scripts,
load remote resources, play media or fetch footnotes in another spine item.
It supports local CSS, embedded outline fonts including EPUB font obfuscation,
PNG, JPEG and SVG. Collection variants, variable font axes and color bitmap
glyphs are outside the reference painter's current scope. SVG text uses
LunaSVG's own font selection. HTML glyph counts exclude text drawn inside SVG. Blur uses three
separable passes. Oversized viewports, archives, fonts, images, deep nesting
or excessive effect work can fail with a diagnostic.

See the [conformance principles](../../conformance/README.md) and
[optional browser comparisons](../../conformance/layout/README.md). Devices can
use different fonts and screen densities. Match reading behavior and original
text, and allow the page to reflow.

## First confirmed page

~~~sh
python3 conformance/experiments/build.py build-reference/flow-books
build-reference/examples/reader-render build-reference/flow-books/seaside-station.epub --spine 2 \
  --first-page --width 390 --height 844 --font conformance/experiments/fonts/FieldJP-Regular.otf \
  --output first.png --json first.json
~~~

The renderer calls `next()` once. In the JSON, `firstPageOnly` marks this scope and
`layoutComplete` says whether the chapter ended in that slot. The pages array
describes the single physical sheet requested. A leading blank can precede the
content in the scene. Source nodes and optional reading order remain chapter-wide.
Cache replay covers just this committed scene. The mode excludes chapter-wide
search, navigation, media overlays, spreads, resume, continuous layout and preview.
For Flow with a preview or first page, `timingsMs.flowReady` and `firstSlot` are
cumulative milliseconds through model construction and the first successful
layout step. See [benchmark procedures](../../conformance/benchmarks/README.md).
