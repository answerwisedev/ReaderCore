# Inline horizontal cells in Seaside Station

The offline sweep builds a Japanese EPUB from both existing
[Seaside Station](../experiments/japanese/vertical.xhtml) chapters.
It keeps the story, embedded Field JP font and license. The derived
book has its own content-based identifier. The script edits only temporary
copies of the chapters.

Run from the ReaderCore root with Python 3.9+ and a built reference renderer.

```sh
python3 examples/render/test_vertical_combined.py build-reference/examples/reader-render
python3 conformance/vertical/reflow.py build-reference/examples/reader-render \
  --out /tmp/reader-station
```

The first command checks isolated examples at a large type size, including
one through four digits, an overlong run, two Latin letters, two separate
ruby groups with multiple readings and a selection inside a year.

The second command runs 60 layouts of the EPUB. It opens both spine
orientations from the publisher's CSS and overrides the vertical chapter
once more with `vertical-lr`. Each direction is exercised with one and two
columns, both paragraph strategies and five viewport sizes, from 320 × 480
through tablet landscape. The chapter still uses right-to-left page order.

## What to look for

- In the station notice the groups `2026`, `4`, `07`, `12`, `RC` and `27`
  read horizontally inside individual vertical cells. Ordinary Latin text
  such as the platform letters A and B remains sideways. Switching to the
  horizontal chapter restores natural widths.
- The reading of 海辺 is split into two base and reading pairs. Its over
  position is on the right in vertical writing and above in horizontal
  writing. The reading of 防波堤 uses the opposite side. Both readings
  retain an overlap with their own base along the line.
- The year selection contains only the middle digits `02`. A second saved
  quote spans the whole notice, including all six horizontal groups.
  The same original text and UTF-8 endpoints must survive both direction
  changes and column reflow.

Every layout compares its own first-page preview and completed image,
replays the scene cache, restores the cursor at every non-final content
boundary and checks the original text ranges. The optimized runs also
paint each page with combined cells and locate their red ink. These probes
check that the ink stays inside the reported cell, retains vertical extent
and reaches each horizontal glyph interval. No reference screenshot,
per-device pixel tolerance table or system font is required.

With `--out` the directory contains `seaside-station-combined.epub`,
`report.json` and selected phone and tablet pages. The report records
renderer and EPUB hashes, quote endpoints, layout counts and per-case
observations. `cellPages` uses the CLI's one-based page numbers.
`selectionSlots` contains zero-based content-page and logical-column
indices for the longer quote. `crossColumns` counts selections covering
multiple column indices. `crossPages` counts selections spanning pages.
These counts can overlap. `inkChecks` counts individual groups tested on
clean page images.
