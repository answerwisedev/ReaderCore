# Columns on a finite page

[FlowCursor](../../book-core/include/book/core/html_flow.h) can flow a chapter
through equal-width columns within each content page. This is an opt-in
experimental layout path. The ordinary rich document path and the presentation
of two finished pages as a spread have separate controls.

## Reproduce the comparison

Build the [reference renderer](../../examples/render/README.md) and run
the following from the ReaderCore checkout with Python 3.9 or later.

```sh
exe=build-reference/examples/reader-render
out=build-reference/layout/columns
python3 conformance/columns/check.py "$exe" --out "$out"
python3 conformance/columns/reflow.py "$exe" --out "$out/reflow.json"
```

Open the generated `index.html` offline. It compares the same source range
in the two layouts. Change the book, viewport and page, or jump to the next
changed page. A single column needs only one image. Select an image to see the
original PNG. The viewer also links the actual test EPUBs and `report.json`.
The optional Playwright check needs Chromium and WebKit.

```sh
node conformance/columns/check_gallery.cjs "$out"
```

| Book | What to inspect |
|---|---|
| [Tide Notebook](../footnotes/float_reflow.py) | Text wraps around the lighthouse with its caption. The short note and the long letter start with their calls. A continuation can occupy a column on its own. |
| [The Bell in the Fog](../tables/watch.xhtml) | The log continues across columns. The time and tide stay with the start of a long entry. Copies of its column headings have no source offsets. |
| [Seaside Station](../experiments/japanese/vertical.xhtml) | Vertical lines run right to left within each horizontal band. Reading proceeds to the next band, preserving ruby and sideways text. |

The responsive suite renders three chapters at five sizes, using two paragraph
strategies and three fill modes. The preferred width is 310 CSS pixels, with a
28 CSS pixel gap. It checks 90 layouts, including sizes adjacent to changes
in the number of columns. It compares per-page source offsets and column
occupancy to sequential layout at **the same size**. It checks previews and
cache replay within each run. Across sizes it checks source fidelity, reading
order and geometric relationships. No reference screenshot is required.
The [second sweep](reflow.md) exercises portable selections over 120 layouts.

## Host and publisher controls

```cpp
using namespace bookcore::html;
FlowOptions options;
options.columns = FlowColumns{.count = 3, .width = 310, .gap = 28,
                              .fill = ColumnFill::BalanceAll};
FlowCursor cursor(source, path, width, height, host, fonts, options);
const auto layout = cursor.columns();
```

The numbers above are example reading preferences. `count` caps the number
of columns and `width` gives the preferred minimum along the inline axis.
Zero means automatic. The cursor divides the available space after the body
insets and gaps. A single column can be narrower than the preference.
Forcing a count without a width can leave an indivisible item too wide.
Host count and width replace the publisher pair together. Omit
`options.columns` to use the publisher style. Gap and fill can be omitted
individually to keep their CSS values.

The publisher can use `columns`, `column-count`, `column-width`,
`column-gap`, `column-fill` and a solid `column-rule` on the chapter body.
A root column definition is available when the body has no definition.
Flow supports one set of up to 64 columns on a page. Nested multicolumn
containers, spanning elements and vertical tables are outside this scope.
Continuous reading keeps one full-width surface. The layout does not insert
blank parity pages between columns.

| CSS fill | Host setting | When balancing runs |
|---|---|---|
| `auto` | `ColumnFill::Auto` | Sequential fill only |
| `balance` | `ColumnFill::Balance` | Last page and pages ending at an explicit page break. Default for multiple columns |
| `balance-all` | `ColumnFill::BalanceAll` | Every eligible content page |

A forced column break advances to the next available track. A forced page
break skips the remaining tracks. Horizontal RTL starts on the right.
Horizontal local footnotes sit at the foot of their own column. Rules and
illustration sizes follow the available space. Trials cannot shrink an image
to make an otherwise infeasible distribution fit.

## Guarantees and limits

The [solver](../../book-core/src/html_flow_columns.cpp) first lays out the
page in reading order. It tries a direct line distribution, then at most seven
common height probes and one replay. Equal lines use the same floating-point
advances as the line fitter. A candidate must reach the same body, table,
footnote and deferred-float positions. It must reduce the sum of squared
deviations in occupied space without increasing the tallest column. Floats,
keeps, widow and orphan constraints, indivisible rows and mandatory breaks
can make uneven columns the best verified choice. No global optimum is
promised. A longer chapter does not expand the trial count for a page.

Only the accepted result reaches the layout stage callbacks. A failed stage
rolls back all its columns and staged notes. The first trial can save
unpainted line plans for full-width paragraphs, up to 4,096 atoms and cells
combined for the page. Retries share glyph data. Mixed-direction text,
changes to exclusion bands, pending figures and frozen line prefixes bypass
this reuse. Paragraph diagnostics can still report more than one preparation.

While testing a page the table
pager can reuse intrinsic widths, its heading and one extra row group, with
separate caps of 4,096 shaping units and 4,096 retained layout items. Row
splits are rebuilt for the new space. The extra group is released when the
page is confirmed. Cold restore works independently of these optimizations.

Each occupied track has a `Scene::flow_fragments` entry with zero-based
content page and reading-order column, physical box, occupied block extent,
axis and half-open command range. The one-based `flow_fragment` in text
geometry indexes **that scene's** entries. Zero means no ownership.
A window projection remaps these indices. Never persist them as a reading
position. Use original text anchors and portable quotes. Touching columns or
pages can share an edge without merging highlights across it.

Scene cache v36 retains [formula trees](../math/README.md) and track
ownership and [combined text](../vertical/README.md). The [math EPUB](../math/field.md)
checks that a horizontal formula stays in one column after a type size
change. Rebuild prior caches and incompatible
layout checkpoints from the publication. A change to the resolved columns
invalidates the old checkpoint even if the viewport stays the same.
