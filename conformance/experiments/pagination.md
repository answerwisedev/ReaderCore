# Resumable pagination and standalone plates

The [Tide notebook](README.md) contains a long letter in a footnote, followed
by two independent illustration chapters. Use the packaged EPUB to retain
its relative font, stylesheet and image references.

## Reproduce the checks

From the repository root, point the commands at a build with examples and
tests enabled. The two Python scripts create their own temporary books.

```sh
ctest --test-dir build -R '^book_core_html_pagination_test$' --output-on-failure
python3 conformance/experiments/check.py build/examples/reader-render
python3 conformance/experiments/check_plate.py build/examples/reader-render
```

To inspect a page and its source geometry, generate a book and write the
results outside the source tree.

```sh
python3 conformance/experiments/build.py /tmp/flow-books
book=/tmp/flow-books/tide-notebook.epub
build/examples/reader-render "$book" --spine 1 --page 6 --width 360 --height 540 \
    --resume --cache-replay --output diary.png --json diary.json
build/examples/reader-render "$book" --spine 2 --width 960 --height 260 \
    --fit-plate --highlight 灯塔 --save-quote lamp.bin --output plate.png --json plate.json
build/examples/reader-render "$book" --spine 2 --width 200 --height 430 \
    --fit-plate --load-quote lamp.bin --resume --cache-replay --spread rtl \
    --output spread.png --json spread.json
```

## Use a page cursor

[PaginationCursor](../../book-core/include/book/core/html_pagination.h) starts
with an already laid-out, immutable chapter. It validates fragmentation and
table metadata and indexes references once. Proving that a terminal note
group is isolated can require examining all paint commands. Each call to
`next()` commits one sheet without generating the remaining page map.
The convenience function `paginate_continuous_scene` drains this same cursor.

```cpp
using namespace bookcore::html;

PaginationConfig config{.viewport_height = 540};
PaginationCursor cursor(scene, config);
if (auto page = cursor.next()) {
    auto frame = compose_page(scene, *page, config);
    // Paint each mapped fragment from the immutable scene.
}
auto saved = cursor.checkpoint();

// In another session with the same chapter layout and configuration
PaginationCursor resumed(reloaded_scene, config);
resumed.restore(saved);
auto following_page = resumed.next();
```

Keep the scene alive while the cursor exists. Pass any external note scenes
and resolved references in the same order when reconstructing the cursor.
Supply those source scenes to `compose_page` as well. Table headers and footers
are derived from the next source position. The cursor carries sheet parity,
pending note continuations and earlier promotions that can affect later body
paint. Calling `next()` at the end returns `std::nullopt`.

- Stop between sheets to suspend work. `maximum_pages` counts blank sheets
  and note-only continuations. Exceeding a page or pending-note budget raises
  `std::length_error` without consuming the next page.
- Version 1 uses 44 bytes plus eight bytes per pending note and four per
  outstanding promoted band. The limits are 4,096 pending notes and 65,536
  bands. A checkpoint contains no borrowed pointers or prior pages.
- The first checkpoint or restore computes an input fingerprint from the
  document text, layout geometry, pagination settings and note sources.
  Rebinding process-local font handles preserves it. Corrupt or mismatched
  state raises `std::invalid_argument` and leaves the previous cursor intact.
  Treat checkpoints as local cache data. The checksum detects accidental
  changes. Persist reading positions separately with source anchors.
- The CLI's `--resume` is a verification mode. It compares against the entire
  page map and rebuilds the cursor after every sheet, up to 1,024 sheets.
  Use the C++ cursor directly to measure the work for just one page.

### Where the footnotes went

At 360 × 540, the supplied fonts and publisher styles produce a short note
and a multi-page letter. The body ends before the first note. As ordinary
content runs out, the letter continues on note-only sheets. A final body
slice can own the remaining logical source through the end of the scene.
Use the clips and destinations from `compose_page` for painting. The raw
`source_bottom - source_top` can exceed the visible body height.

The core can separate a trailing group of notes with distinct earlier
references when the text and bounds account for all remaining ink.
This covers long notes and short notes separated from the last reference
by a page or followed by empty space. In particular, a short note already
shown in a footer should not reappear alone on the final sheet.
Overlaps, unrelated content, ambiguous references and unsupported decoration
can retain the ordinary in-flow representation. Continuous scrolling keeps
the original scene. The tests compare both source coverage and actual page
fragments to detect gaps or duplication.

## Fit a standalone illustration

Use [fit_standalone_plate](../../book-core/include/book/core/html_plate.h)
only for an illustration spine item. First lay it out at the target width
so the real fonts and author or reader settings determine caption wrapping.

```cpp
auto fitted = fit_standalone_plate(scene, viewport_height, platform);
const Scene& paged = fitted ? *fitted : scene;
PaginationCursor pages(paged, PaginationConfig{.viewport_height = viewport_height});
```

The helper uses the original image aspect ratio and available figure width.
It reserves the caption's measured height and gap, mirrors the figure's top
inset at the bottom and centers the group. Text moves by translation. Its
baselines, links and element anchors follow the same layout, and UTF-8 source
ranges and glyph advances stay intact. Build interaction indices on `paged`.
When changing the width or typography, start from a fresh layout.

A captioned plate requires image, caption and surrounding figure geometry
that can be identified in the scene. Mixed chapters, extra drawing layers,
ambiguous geometry and insufficient space return `std::nullopt`. The CLI
reports failure when explicitly asked to fit an ineligible chapter.

The checks compare both SVG and PNG at 200 × 430, 360 × 540, 960 × 260 and
720 × 960 with larger reader type on the last profile. They verify one-page
fit, equal top and bottom margins, retained line breaks and quote geometry,
cache replay, and the occupied half of left-to-right and right-to-left
spreads. The two illustration formats share geometry. Raster comparison
uses a direct render and a cache replay of the same format on the same host.
