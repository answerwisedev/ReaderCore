# Page layout experiments

Two original, reflowable EPUB 3 books exercise page layout, annotations and
writing direction. The chapters, illustrations and checked-in fonts are
self-contained. Use the same EPUB bytes across readers. Record its SHA-256,
reader build, viewport, margins, enabled publisher styles and font settings
with each observation.

See [finite pages](pages.md) for the C++ cursor and checkpoint contract
and [chapter pagination](pagination.md) for paginated notes and plates.

## Build and inspect

From the repository root, use Python 3.9 or later. Building the books and
checking them uses the standard library and works offline. The checks also
require the reference renderer.

```sh
python3 conformance/experiments/build.py /tmp/flow-books
python3 conformance/experiments/check.py build/examples/reader-render
python3 conformance/experiments/check_vertical.py build/examples/reader-render
python3 conformance/experiments/check_updates.py build/examples/reader-render
python3 conformance/experiments/check_plate.py build/examples/reader-render
```

The builder fixes the ZIP metadata, stores each file without compression and
derives a distinct package identifier from the embedded resources. Its
modification date identifies the fixture edition. Keep generated books
outside version control. The source files use book-relative sibling folders.
Render the packaged EPUB so the reader can resolve styles, images and fonts
from its resource root.

Both books passed [EPUBCheck](https://www.w3.org/publishing/epubcheck/)
5.4.0 with zero errors and warnings. To repeat package validation with a
local installation, run the following commands separately.

```sh
epubcheck /tmp/flow-books/tide-notebook.epub
epubcheck /tmp/flow-books/seaside-station.epub
```

## 潮线手记 · Tide notebook

| Spine | Source | What to inspect |
| --- | --- | --- |
| 1 | [Harbor diary](coast/harbor.xhtml) | Chinese, Latin, times, two local footnotes and repeated text |
| 2 | [Vector illustration](coast/vector.xhtml) | The original [lighthouse SVG](images/beacon.svg) and caption |
| 3 | [Bitmap illustration](coast/bitmap.xhtml) | The same plate and caption using a [PNG](images/beacon.png) |

In chapter 1, follow links `#short-ref` and `#long-ref` to their respective
notes and back. The second note is a complete letter. At 360 × 540, inspect
the page turns through the last paragraph. `check.py` verifies that the
short note appears once, the long note occupies consecutive source slices,
and no note text is duplicated in the body. It repeats the audit at 720 × 960
with both publisher styles and a 26 px reader setting. Other readers may use
a popover or an endnote instead of page-bottom fragments.

The sentence `水面比昨天高了一格。` occurs in the morning and evening entries.
The second occurrence belongs to `#south`. Save a quote, change the viewport
and font size, then verify the resulting document text range and highlight
geometry. Report coordinates are in the chapter scene. To see a highlight
on an exported page, choose the page containing it.

```sh
book=/tmp/flow-books/tide-notebook.epub
build/examples/reader-render "$book" --spine 1 --width 360 --height 540 \
  --highlight '水面比昨天高了一格。' --occurrence 2 --save-quote south.bin \
  --output diary.png --json diary.json
build/examples/reader-render "$book" --spine 1 --width 720 --height 960 \
  --mode reader --font-size 26 --load-quote south.bin --output large.png --json large.json
```

The two plates share their intrinsic 3:4 ratio and stylesheet. The available
line width and a height cap of `75vh` control their size. Tests compare actual
image geometry, aspect ratio, page fit, and caption placement in both
portrait and landscape. Raster antialiasing can differ between formats.
The optional `--fit-plate` mode centers the image and its caption as one
unit. [Plate checks](check_plate.py) also cover wrapped captions, selection
geometry, very short viewports and two-page spreads. See the
[pagination notes](pagination.md) for the underlying limits.

## 海辺の駅 · Seaside station

The navigation entries 縦書き and 横書き switch between [vertical](japanese/vertical.xhtml)
and [horizontal](japanese/horizontal.xhtml) chapters. The documents differ
only in the `writing-mode` declaration. Their text, UTF-8 ranges, ruby and
element IDs match. The spine has right-to-left page progression so that
the first chapter follows Japanese reading order.

```sh
book=/tmp/flow-books/seaside-station.epub
build/examples/reader-render "$book" --spine 1 --writing-mode auto \
  --width 480 --height 640 --output vertical.png --json vertical.json
build/examples/reader-render "$book" --spine 2 --writing-mode auto \
  --width 480 --height 640 --output horizontal.png --json horizontal.json
```

`check_vertical.py` uses the finite-page text layout. It checks the two column
progressions, rotated ASCII runs in `#numbers`, vertical glyph substitutions,
line-edge punctuation and three ruby readings. A 95-character passage from
`#selection` crosses columns. The check reuses a saved selector across
directions and verifies the corresponding boxes. Preview and resumed cache
renders are compared with the first final page. The test also compares each
half of a right-to-left spread against the two individual pages, pixel by
pixel. A continuous vertical view must start at the right edge and preserve
the first visible quote after translating the scene into viewport coordinates.

## Local resource changes

[check_updates.py](check_updates.py) creates a temporary copy of
[Soundings](../publication/notes.xhtml) with an image and a linked stylesheet.
Within each scenario the XHTML bytes and URLs stay fixed. The test changes
local files between fresh invocations, restores the same saved quote, and
replays the completed scene for each resource state. This separates changes
to paint from changes to line breaks and page composition.

| Local file change | Observation at 360 × 540 |
| --- | --- |
| A PNG arrives in a reserved 90 × 120 box | Pixels change while text positions, page breaks and highlight boxes stay fixed. |
| An SVG arrives without declared dimensions | The missing image initially occupies no space. Once available, its intrinsic aspect ratio produces a 270 px high box. Subsequent text and highlights shift down together. |
| The stylesheet enlarges only the offscreen footnote | The continuous first viewport stays pixel-identical. The note reservation grows from 22 to 72 px, and the first body slice ends earlier. |
| The stylesheet enlarges the body font | Text reflows, the first viewport changes, and the saved quote resolves to the same DOM byte range. |
| The stylesheet disappears | The reference host falls back to empty CSS. The current synchronous host reports that the external stylesheet is empty or unavailable. Restoring the initial sheet reproduces the initial geometry and pixels. |

The [HTML platform](../../book-core/include/book/core/html_document.h)
queries image dimensions and reads stylesheets synchronously. For fixed
resources its staged preview matches the first continuous viewport. The
composed first page may differ because pagination reserves footnote space.
The finite-page text experiment separately compares its preview with the
finished first page. These checks do not exercise a live resource callback,
an in-place reflow, automatic cache invalidation or changes during a single
render. The CLI starts a new process for each observation.

## Assets and reproducibility

The lighthouse artwork was drawn for this fixture. Its checked-in PNG
is a 900 × 1200 rendering of the original SVG. To regenerate it, run
`python3 conformance/experiments/rasterize.py build/examples/reader-render`.
Review visual changes if the SVG renderer changes.

The Latin face is the shared [Source Serif 4 Regular](../fonts/README.md).
**Field JP** and **Field SC** are modified, renamed subsets of
[Noto Sans JP](https://github.com/notofonts/noto-cjk/blob/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/SubsetOTF/JP/NotoSansJP-Regular.otf)
and [Noto Sans SC](https://github.com/notofonts/noto-cjk/blob/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/SubsetOTF/SC/NotoSansSC-Regular.otf).
© 2014–2021 Adobe. The subsets remain under the
[SIL Open Font License 1.1](fonts/LICENSE-CJK.txt). Original copyright
and license records stay in the fonts. Full font notices appear in each
book's navigation document.

The subsets retain the chapter text, alt text, printable ASCII and the
layout closure of those glyphs. Offline checks verify the asset digests,
font coverage, vertical metrics (`vhea`, `vmtx`, `VORG`), vertical substitution
features (`vert`, `vrt2`) and positioning features (`halt`, `vhal`). These are
test fonts with limited coverage.

To reproduce the subsets, run the following commands in this directory
inside a Python virtual environment. The script verifies the upstream
hashes before processing the originals. Add `--source-dir PATH` to use
local `NotoSansJP-Regular.otf` and `NotoSansSC-Regular.otf` files instead of
downloading them.

```sh
python3 -m pip install fonttools==4.60.2
python3 build_fonts.py --check
```

After intentional source changes, regenerate subsets without `--check`,
inspect the results and refresh [SHA256SUMS](SHA256SUMS) using
`shasum -a 256 fonts/* ../fonts/SourceSerif4-Regular.otf ../fonts/LICENSE-SourceSerif.md images/* > SHA256SUMS`.
