# Fixed-layout EPUB

*The Long Way Home* follows seven cranes over a salt marsh. Open the book
at spine item 2 on a landscape screen. A crane, the sun and a waterline
cross the seam between two independently selectable XHTML pages. Switch
to portrait to see just the west bank. The same quote still points to
the same bytes in the chapter.

## Render the book

Run from the ReaderCore root with CMake 3.22.1+, a C++20 compiler and
Python 3.9+. These commands use a single-configuration generator. The
[book builder](publication.py) uses the Python standard library and
packages the artwork, [Source Serif 4](../fonts/README.md) and its license.
Open the EPUB so the reader can use the spine metadata and embedded font.

```sh
cmake -S . -B build-reference -DCMAKE_BUILD_TYPE=Release \
  -DREADER_CORE_BUILD_EXAMPLES=ON -DREADER_CORE_BUILD_TESTS=ON \
  -DREADER_CORE_BUILD_DOMAIN=OFF -DREADER_CORE_BUILD_DICTIONARY=OFF
cmake --build build-reference --target reader-render --parallel 4
exe=build-reference/examples/reader-render
out=build-reference/layout/fixed
python3 conformance/fixed/publication.py "$out"
book="$out/the-long-way-home.epub"

"$exe" "$book" --spine 2 --width 960 --height 640 --hit 315 598 \
  --highlight "Each leaves a little ladder" --save-quote "$out/ladder.bin" \
  --preview "$out/clean.png" --output "$out/river.png" --json "$out/river.json"

"$exe" "$book" --spine 2 --width 390 --height 780 --cache-replay --resume \
  --load-quote "$out/ladder.bin" --output "$out/west.png" --json "$out/west.json"

"$exe" "$book" --spine 3 --width 960 --height 640 --drag 315 598 561 500 \
  --output "$out/drag.png" --json "$out/drag.json"
```

The first tap hits `east.xhtml#east` on the west page. The drag command
starts a selection on the left and ends on the right, even though the
focused item is 3. Compare `selection` and `highlights` in the first two
reports. Source positions stay stable while display rectangles change.

| CLI spine | Authored size | Landscape view in this edition |
| --- | --- | --- |
| 1 | 480 × 640 | Centered XHTML cover |
| 2 and 3 | 480 × 640 each | Explicit left and right pages showing opposite halves of [one illustration](marsh.svg) |
| 4 and 5 | 480 × 640 each | An [SVG chart](flight.svg) with a nonzero viewBox origin paired automatically with [field notes](field.xhtml) |
| 6 | 640 × 480 | A single landscape page with the moon clipped at its right edge |

## Reading controls

The [reference renderer](../../examples/render/README.md) reads the effective
`rendition:layout` of the selected spine item. For `pre-paginated` content,
`--width` and `--height` describe the whole output surface, including both
pages and any margins. Each resource supplies one page. The CLI and its
JSON use **one-based** spine numbers. Use `previousSpine` and `nextSpine`
to turn a view at a time. Either member opens the same spread.

| `--fixed-spread` | Pairing policy |
| --- | --- |
| `publisher` (default) | Pair eligible `auto` and `landscape` items when width exceeds height. Allow `both` in either orientation. |
| `single` | Center the focused fixed page alone. |
| `facing` | Also allow `auto` items to pair in portrait or on a square display. |

A centered page or `spread-none` always stands alone. A lone left or right
slot can reserve a blank opposite page. The binding direction controls
reading order. A reflowable neighbor uses its own paginator. The reference
host records the orientation hint and leaves rotation to the application.

* `--hit X Y` and `--drag X1 Y1 X2 Y2` take display coordinates. A hit
  reports the owning spine and local point. A tap in a blank slot or outer
  margin returns `null`. The drag endpoints must both hit text clusters.
* `--highlight` and `--load-quote` search the focused document. Save the
  book identity and spine item with a quote. Use `--drag` separately from
  these options. `--preview` writes the complete view without highlights.
* `--resume` rebuilds the plan from each displayed spine position.
  `--cache-replay` serializes each scene and restores its fonts before
  painting. Both checks still perform the initial layout.
* Fixed pages keep publisher styles even with `--mode reader`. The CLI
  rejects custom CSS, paragraph and column controls, continuous mode, page numbers beyond
  1, `--fit-plate`, `--spread`, `--progression` and `--first-side`.

## Host integration

The C++ API uses **zero-based** spine indices. Open the package with
[`open_publication`](../../book-core/include/book/core/epub_publication.h).
Each `SpineItem::rendition` includes package defaults and local overrides.
[`RenditionPlan`](../../book-core/include/book/core/epub_fixed.h) needs
only the package and the available surface. Follow `first()`, `previous`
and `next` for linear reading. Nonlinear items remain directly addressable.

In this C++20 example, `load` resolves each requested item and supplies
its bytes, book-relative resource path, media type and a document-local
platform owned by the host. For manifest fallback chains use
`resolve_manifest_fallback` with `fixed_document_type` to test support.
Check the resolution status before using the manifest index.

```cpp
#include <book/core/epub_fixed.h>
#include <functional>
#include <string>
#include <vector>

namespace epub = bookcore::epub;
namespace html = bookcore::html;

struct PageInput {
    std::string source, href, media_type;
    html::Platform& platform;
};

std::vector<epub::FixedSelection> select_on_view(
    const epub::Publication& book, std::size_t focus, epub::FixedViewport display,
    epub::FixedPoint from, epub::FixedPoint to,
    const std::function<PageInput(std::size_t)>& load) {
    const epub::RenditionPlan plan(book, display);
    const auto& view = plan.view(focus);
    if (!view.fixed) return {}; // The host handles reflowable chapters separately.

    std::vector<html::Scene> pages;
    for (const auto& slot : view.pages) {
        auto input = load(slot.spine_index);
        pages.push_back(epub::layout_fixed_page(
            input.source, input.href, input.media_type, input.platform,
            book.metadata.language));
    }

    std::vector<epub::FixedViewport> sizes;
    std::vector<const html::Scene*> scenes;
    for (const auto& page : pages) {
        sizes.push_back({page.width, page.height});
        scenes.push_back(&page);
    }
    const auto placements = epub::compose_fixed_view(view, display, sizes);
    const epub::FixedViewIndex index(placements, scenes);
    return index.select(from, to);
}
```

Keep the plan alive while using its view reference. Finish growing the
scene vector before taking addresses. The scenes must stay alive, immutable
and at stable addresses while the index exists. Keep pages, sizes and
scene pointers in reading order, including for right-to-left books.

* **Paint in author coordinates.** Clip to the placement's
  `destination`, translate to its origin and apply its uniform `scale`.
  Paired pages share that scale and meet at a common edge even when their
  source dimensions differ. See the [reference host](../../examples/render/fixed.cpp).
* **Map interactions through the placement.** `FixedPlacement::project`
  clips an author box and returns
  display geometry. `unproject` takes a display point back to the page.
  The physical right page owns the seam. `FixedViewIndex::hit_test`
  returns local text, link and media geometry. Resolve relative links
  against the resource that owns the hit.
* **Copy visible text.** `select` includes the clusters at both endpoints and returns
  segments in spine order for either drag direction. Use each segment's
  `text` or `visible_ranges` for copying. Its outer `range` can span hidden
  content. Offsets are UTF-8 bytes in decoded DOM text nodes. Highlights
  are already clipped display rectangles.
* **Retain the focused spine index on resize.** Rebuild the plan, placements
  and interaction index for the new display. Reuse unchanged author scenes
  and load newly visible neighbors. After [scene deserialization](../../book-core/include/book/core/html_scene_cache.h)
  call `rebind_scene_fonts` on the corresponding platform.

## Checks and limits

```sh
python3 conformance/fixed/check.py "$exe" --smoke
python3 conformance/fixed/check.py "$exe" --out "$out"
```

[The local check](check.py) runs two display sizes in smoke mode and six in
the full run. It verifies page traversal, source ranges, font binding,
artwork at the seam, clipping, cache replay, quotes and reversed drags.
Variants exercise RTL binding, mixed layouts, a missing viewport and
clipped links. Open `$out/index.html` offline and inspect `$out/report.json`.
The [browser comparison](browser.md) uses Chromium and WebKit. The
[W3C fixture guide](w3c.md) lists separate checks and manual observations.

* XHTML requires numeric width and height in its first viewport meta
  element. SVG requires a root `viewBox` with positive dimensions.
  Device-relative values such as `device-width` are unsupported. Invalid
  sizes fail when the document is requested.
* A standalone SVG yields a single graphic command. Its internal text
  and links have no independent selection or hit regions. Use XHTML text
  over artwork for selectable labels.
* Fixed pages show the initial viewport of overflow boxes and wide tables.
  They have no independent horizontal panning. Link and media hit regions
  use rectangles, so rounded corners and visual occlusion can differ from
  the painted outline. Hosts provide navigation, media playback and zoom.
