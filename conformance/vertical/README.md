# Vertical typography in ReaderCore

The experimental [page cursor](../experiments/pages.md) supports horizontal text
inside a vertical line, one level of grouped or paired ruby, and contextual
punctuation. The reference painter and text index use the same positions.
The host must explicitly opt into this path.

## Inspect the result

Run from the repository root with Python 3.9+ and CMake.

```sh
cmake -S . -B build-reference -DCMAKE_BUILD_TYPE=Release -DREADER_CORE_BUILD_EXAMPLES=ON
cmake --build build-reference --parallel 4
exe=build-reference/examples/reader-render
ctest --test-dir build-reference -R 'vertical|paragraph|scene_cache' --output-on-failure
python3 conformance/vertical/check.py "$exe" --out build-reference/vertical/gallery
python3 conformance/vertical/reflow.py "$exe" --out build-reference/vertical/reflow
```

Open `build-reference/vertical/gallery/index.html` offline. Switch between
潮线手记 and 海辺の駅 and choose the writing direction. Both sides use the
same renderer, text and font resources. The first style preserves punctuation
spacing, keeps letter and digit runs in the normal orientation, and centers
readings. The second style combines highlighted runs, permits contextual
spacing and puts the last Japanese reading on the other side. Each download
contains the displayed excerpt as its first chapter. The writing-mode menu
overrides the publisher direction only for the displayed image.

The twelve rendered pages are checked against the UTF-8 source, including
glyph ranges, quote restoration, missing glyphs, and the dimensions of
combined cells. See [the longer EPUB sweep](reflow.md) for pagination,
columns, partial highlights, cache replay and resuming in a new cursor.
Use [the browser comparison](browser.md) to inspect the same XHTML in
ReaderCore, Chromium and WebKit. The optional gallery viewer check uses the
same Playwright installation.

```sh
node conformance/vertical/check_gallery.cjs build-reference/vertical/gallery
node conformance/vertical/compare.cjs --exe "$exe" --out build-reference/vertical
```

## Layout rules

- [Text combination](https://www.w3.org/TR/css-writing-modes-4/#text-combine-upright-property)
  accepts `none`, `all` and `digits` with a limit of 2, 3 or 4. The default
  digit limit is two. A longer sequence stays uncombined. A digit plus a
  combining mark is one grapheme and cannot be split to meet the limit.
  The DOM adapter accepts legacy WebKit and EPUB spellings. One combined
  command always belongs to one original text node. The adapter does not
  concatenate text through nested markup. Use a separate span for each
  group. Horizontal reading restores regular inline shaping.
- The [shaper](../../book-core/src/html_page_vertical.cpp) lays out the
  contents horizontally, including local direction, font fallback and
  collapsed whitespace. It requests OpenType `hwid`, `twid` or `qwid` for
  two, three or four graphemes. If the result still exceeds an em, it
  reduces the physical x scale only. Shorter runs are centered. There is
  no additional tracking inside a combined group.
- [Ruby](https://www.w3.org/TR/css-ruby-1/#rubypos) supports an implicit
  base, explicit `rb` groups, alternating pairs and parallel sequences of
  bases and readings. A pair stays on one line. Separate pairs can wrap.
  In vertical writing `over` is physically right and `under` left in both
  column progressions. Horizontal writing places readings above and below.
  The line reserves room independently on both sides. `ruby-align` accepts
  `start`, `center`, `space-between` and `space-around`. The last two distribute
  excess measure between eligible CJK characters. A combined cell remains
  indivisible. There is no ruby overhang into neighboring text.
- The [spacing subset](https://www.w3.org/TR/css-text-4/#text-spacing-trim-property)
  handles adjacent upright opening and closing punctuation in the body.
  With `normal`, the paragraph planner considers the font's `vhal` alternative
  only when glyph identities stay the same and the advance decreases.
  A line break between the marks cancels that adjustment on both sides.
  `text-spacing-trim:space-all`, an explicit `vhal` or `vpal` setting on the
  affected glyph, and nonzero letter spacing on it suppress automatic
  adjustment. Without suitable metrics the original spacing is retained.
  The [punctuation test](../../examples/render/test_vertical_marks.py)
  derives the fit boundary from each font and checks ink before and after
  a break. No reference device or browser image defines the correct width.

## Host and compatibility

Vertical layout uses `VerticalUpright`, `VerticalSideways` and
`VerticalCombined`. For `VerticalCombined`, start at
`(text_x, text_baseline)`. Draw each horizontal glyph with origin
`(text_x + glyph.x * text_scale_x, text_baseline + glyph.y)` and scale its
outline along x once. Do not rotate this run. The cell box, clip, hit point,
selection and caret already use physical coordinates. See the
[reference painter](../../examples/render/painter.h) and
[interaction tests](../../book-core/tests/html_page_vertical_test.cpp).
The separate `MathStretch` axis uses the same x transform for fallback
delimiters in [horizontal formulas](../math/README.md). ReaderCore currently
accepts math in horizontal writing only.

A selection can start inside the year and continue across a column. Store a
source anchor or quote. The nonzero `combined_cell` value groups geometry
within one scene and can change on projection or reflow. The cache format
is **36**. Discard older scene caches and incompatible layout checkpoints,
then rebuild them from the publication. Rebuild clients against the updated
headers before consuming the new display commands.

Vertical RTL paragraphs, mixed block writing modes, ambiguous ruby
spans, multiple annotation levels, inter-character ruby, and arbitrary
cross-element combined runs remain outside this subset. See the
[acceptance criteria](../README.md) for device differences.

## Upright images

Run these checks from the project root with the reference renderer built.
The second command also requires Playwright with Chromium and WebKit.

```sh
exe=build-reference/examples/reader-render
python3 conformance/vertical/images.py "$exe"
node conformance/vertical/images.cjs "$exe" vertical-images.json
```

The native test also runs as `reader_render_vertical_images`. It checks
an inline image between two text runs, asymmetric float margins, caption
placement on a fresh page, scaled dimensions, percentage heights, a column
break, continuous layout and deferred floats across cold restarts with
both paragraph strategies.

The browser comparison loads [the same document](../layout/vertical-floats.xhtml)
in three writing modes. It checks both physical image rectangles, using
integer CSS lengths and an SVG with a 4 to 3 intrinsic ratio. The numeric
assertions apply to these layout inputs only. Glyph rasterization and the
number of lines per page are free to vary across devices.

The native suite also builds the local Tide Notebook EPUB. It saves a
quote in the horizontal lighthouse caption and restores it after switching
to each vertical direction at portrait and landscape sizes. Both the SVG
and PNG chapters must keep the source range, contain the selection inside
the caption and preserve the same illustration geometry.

## Vertical notes

Run `python3 conformance/vertical/notes.py build-reference/examples/reader-render`
for the native check or append an output JSON path for the extended sweep.
The sweep exercises both vertical progressions and paragraph strategies,
two single-column and two double-column sizes, three column fill settings
and continuous reading. Some combinations are equivalent for a single
column. Each run restores the same selection from the horizontal edition
of the letter, verifies UTF-8 source coverage and checks link hit regions.

## Vertical tables

Run `python3 conformance/vertical/tables.py build-reference/examples/reader-render tables.json`
for the full sweep with cold restarts and quote restoration. With Playwright,
Chromium and WebKit installed, run
`node conformance/vertical/table_geometry.cjs build-reference/examples/reader-render geometry.json`.
The browser comparison checks row progression, containment and merged cell
extents in continuous mode. It allows different intrinsic column widths.
