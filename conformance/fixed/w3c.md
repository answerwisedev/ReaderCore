# Fixed-layout checks with W3C EPUB books

[The probe](w3c.py) exercises the reference reader with individual publications
from [w3c/epub-tests at 41a08f9](https://github.com/w3c/epub-tests/tree/41a08f90ec71ae3d57bce69f1c69949f884bdca5/tests).
Each result describes a specific observation in this CLI. Follow the
[W3C procedure](https://github.com/w3c/epub-tests/blob/41a08f90ec71ae3d57bce69f1c69949f884bdca5/README.md#how-to-run-tests-for-epub)
and read each book's own instructions when reporting a reading system's conformance.

## Reproduce

Use Python 3.9 or newer and the [reference renderer](../../examples/render/README.md).
Run from the ReaderCore root. The first command downloads the selected public
files. Keep the work directory outside the repository.

~~~sh
python3 conformance/fixed/w3c.py build-reference/examples/reader-render --out /tmp/reader-w3c
python3 conformance/fixed/w3c.py build-reference/examples/reader-render \
  --fixtures /tmp/reader-w3c/fixtures --out /tmp/reader-w3c-offline
~~~

The second command disables network access in the probe. It also accepts a
checkout of the pinned revision or its `tests` directory. Both modes verify
the same SHA-256 digest before assembling any book. The digest covers each
book in name order, then each path in that book in lexical order, using
the UTF-8 path relative to `tests/`, a zero byte and the raw SHA-256 hash
of the file. The ZIP writer stores `mimetype` first and leaves the fixture
bytes untouched. The [upstream license](https://github.com/w3c/epub-tests/blob/41a08f90ec71ae3d57bce69f1c69949f884bdca5/LICENSE.md)
and individual font licenses apply to the downloaded material.

Open `results.json` to find the observation for each book and its PNG and
layout report paths. The probe exits with a nonzero status on a failed
check. To inspect a spread directly, run

~~~sh
build-reference/examples/reader-render /tmp/reader-w3c/books/lay-pp-page-spread-combined.epub \
  --width 1200 --height 800 --spine 2 --cache-replay \
  --json /tmp/reader-w3c/pair.json --output /tmp/reader-w3c/pair.png
~~~

## What the probe measures

Every render loads a ZIP, replays the scene cache, writes an image and
checks the PNG dimensions, warnings and missing glyphs. Fixed-page checks
compare authored dimensions, scale, placement and sampled pixels. The
viewport probes use single-page mode to isolate clipping from spread choice.

| W3C book IDs | Observable behavior |
| --- | --- |
| `lay-pp-xhtml-icb` and its `_invalid_meta`, `_repeated-in-meta`, `_multi`, `_multi_declarations` and `_units` variants | The first viewport and first dimension declarations take effect. A change in the authored width reveals a red band. Horizontal and vertical one-pixel grid lines remain distinct from white cells across several periods. The two matching-control books also require identical PNGs within each book. |
| `lay-pp-svg-icb_multi` | A 900 × 600 viewBox exposes red. The next 1200 × 600 viewBox exposes the repeating green pattern and its outer boundary. |
| `lay-pp-layout-pre-paginated-spreads`, `lay-pp-page-spread-{left,right,combined}`, `lay-pp-spread-none` | Source indices and physical sides agree with page colors. Neighboring pages meet at the seam. Opening either half of the explicitly paired spread reproduces the same PNG. A right-only opening keeps its blank slot. |
| `lay-pp-spine-overrides_behave-as-global` and `-bis` | An item can switch layout in both directions. The fixed page keeps its green rectangle over the red one. The long text chapters on either side paginate. |

Five additional EPUB 3.3 fixtures carry `belongs-to-collection=deprecated`
at the pinned revision. The report marks them with `historical: true`.
They cover the [EPUB 3.3 fixed-layout rules](https://www.w3.org/TR/epub-rs-33/#sec-fixed-layouts)
for centering, precedence over CSS breaks, landscape versus portrait
spread decisions and the orientation hint. Their IDs are
`fxl-page-spread-center`, `fxl-page-spread-break`, `lay-fxl-spread-both`,
`lay-fxl-spread-landscape` and `lay-fxl-orientation-landscape`.

## Remaining manual checks

Inspect full pages for text clipping, typography, backgrounds and artwork
outside the sampled regions. Check device rotation or an orientation prompt
in a host app. The CLI only records the publisher's orientation preference.
Test device-relative viewport values, right-to-left navigation, zoom,
accessibility and selection on the target platforms separately. A passing
probe covers the listed observations only.
