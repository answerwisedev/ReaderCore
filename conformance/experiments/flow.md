# Finite pages for text, mathematics, illustrations, tables and footnotes

[FlowCursor](../../book-core/include/book/core/html_flow.h) is an opt-in
prototype. It uses BookCore's HTML parser, cascade, source nodes and font
registration. A styled DOM preserves the original node identifiers.
The reading text excludes title, head, style and script text without
renumbering subsequent nodes. CSS is still parsed and applied.
The rich engine's word splitting, hyphenation pass and render tree are
skipped. Flow shapes text in logical inline and block directions and
places each line in a finite page area. The previous page cannot acquire a
new line once the next page starts. The experiment covers horizontal text
with illustrations, tables, local footnotes and a subset of Presentation
MathML, plus both vertical column progressions for text, illustrations,
tables, local footnotes and upright mathematics.

The default [rich chapter path](pagination.md) still handles general floats,
tables, links, figures, notes and [simple inline fractions](../publication/README.md#inline-fractions).
Its PaginationCursor resumes cutting a
finished scene. FlowCursor resumes the actual text layout before a finished
scene exists. Applications should keep using the default path for general
EPUB content.

## Paragraph geometry

Paragraphs resolve percentages against the available track. Horizontal text
uses width, min-width, max-width and the left and right edges. Vertical text
uses height and its limits with the top and bottom edges. Both content-box
and border-box account for padding and supported solid rules. Automatic
margins share remaining space. For overconstrained horizontal boxes the
containing block's direction determines the retained edge, following the
[CSS block width rules](https://www.w3.org/TR/CSS22/visudet.html#blockwidth).

A desktop width that exceeds the track reflows within it. Explicit negative
inline margins can use the reader margins up to the viewport edge in
single-column main text. Columns and notes stay within their tracks. These
rules do not implement general overlapping blocks or margin collapsing.

First-line indentation and nested floats use the resulting content area.
Sibling floats intersect that area. The same insets apply after page and
column breaks. Side rules follow each fragment, with the opening and closing
rules on the first and last fragments only. Checkpoint layout revision 19
invalidates earlier page boundaries after changes to floating block fragmentation. The layout engine supports
vertical, RTL and bottom-caption tables, inline SVG
media, HTML list markers, preformatted/`nowrap` text, backgrounds, text decorations,
multi-block orthogonal containers with cross-page strip pagination, horizontal CJK
`halt` punctuation compression, vertical MathML and bidirectional runs, CSS Text 3
`line-break`/`word-break`/`text-justify` and sideways vertical hyphenation, and
multi-block floating boxes with borders and leading captions.

## Nested flowing blocks

The story builder resolves each descendant against its immediate content
box, then translates paragraph edges, tables and figures into the column.
It retains one flat resume position. Text between block children creates
anonymous paragraphs, so whitespace between tags adds no phantom lines.
A wrapper's target follows its own opening edge. The first and last children
carry its break requests and padding. Side rules cover intervening sibling
gaps and are committed up to each legal rollback boundary.

The [nested suite](../nested/README.md) exercises this model on short pages
and changing widths. Traversal limits include 64 group levels and 524288
ancestor decorations per model. Independent formatting contexts, complete
margin collapsing, positioned boxes and nested multicolumn containers
remain outside the model. Footnote definitions still belong at body level.

## Use and lifetime

Build with HTML, text and bidi enabled. Supply a Platform for resource and
font registration and a FlowFontResolver returning the already loaded
HarfBuzz/FreeType face cascade and its paint descriptors. The two arrays
must use the same order and font restrictions. The
[reference host](../../examples/render/text_platform.cpp) demonstrates the
mapping. Keep platform resources alive until the cursor is destroyed.

```cpp
using namespace bookcore::html;
FlowOptions options;
options.paragraph = ParagraphStrategy::Optimized; // optional, Greedy by default
FlowCursor cursor(source, path, width, height, host, fonts, options, css, language);
cursor.next();
PaginationConfig config;
config.viewport_height = height;
config.progression = direction;         // resolved from the spine or host setting
config.first_page_side = opening_side;  // includes preceding physical pages
if (auto page = PaginationCursor(cursor.scene(), config).next())
    present_first_page(cursor.scene(), compose_page(cursor.scene(), *page, config));
if (!cursor.done()) {
    auto bytes = cursor.checkpoint(resource_revision);
    save_local_cache(bytes);
}
auto full = cursor.finish();
```

Here `present_first_page` and `save_local_cache` are host operations.
`scene()` borrows the growing display list. Consume it synchronously or copy
a projection before continuing. Do not retain a spatial index across calls to
`next()`. On cancellation a failed page rolls back. A retry resumes from the
previous confirmed boundary. `finish()` transfers the scene to the caller.

If the host only needs a confirmed prefix, check `done()` and call
`std::move(cursor).take_prefix()` after a successful step. This transfers
the scene without laying out any more pages and consumes the cursor.

For sequential reading, wrap a fresh paginated cursor in `FlowPageStream`.

~~~cpp
FlowPageStream stream(FlowCursor(source, path, width, height, host, fonts, options, css, language));
while (stream.next()) {
    const auto& slot = stream.page();
    present_slot(stream.pages_emitted() - 1, slot.fragmentation_breaks.front().page_side, slot);
}
~~~

The host operation `present_slot` tracks binding, physical parity and spacer
sheets. Each borrowed scene has local page 0, local coordinates, its own
anchors, links and paint, and chapter-wide source nodes and reading order.
An exception during a page leaves the previous page available for retry.
A successful step invalidates previous indices. During a step two slots
can coexist. Previously visited anchor IDs, the source model, fonts and
pending paragraph, table, float and note work remain live. For arbitrary
backward access, keep a separate page cache or use the accumulating cursor.
Do not treat a page scene as a chapter-wide geometry index.

The cursor reuses context-free shaping results up to 128 input bytes,
rebasing each run and glyph to the current UTF-8 source range. Contextual
shaping bypasses reuse. `FlowOptions::shape_cache_bytes` defaults to 1 MiB
of estimated payload and accepts zero to disable caching. A separate 4096
entry limit bounds bookkeeping. Scene commands can retain shared glyphs
after eviction. Cache configuration has no effect on checkpoint identity.

For a local cache hit, construct a new cursor for the same document and call
`restore(bytes, resource_revision)` before calling `next()`. The host revision
must cover **all external inputs**, including linked CSS, font bytes, face
selection, fallback order, image resources and intrinsic dimensions.
Source, path, language, user CSS, device scale, viewport, resolved writing
mode, resolved columns and paragraph strategy are checked separately.
The current checkpoint format is BLF v6. An internal layout revision also
invalidates earlier page choices when the default break rules change.
A checkpoint stores the confirmed scene
prefix and the next source position. Chapters with floats retain the
pending figure indices. When a new exclusion changes an interrupted
paragraph, the checkpoint stores the line ends already fixed at the last
replan, including discretionary cuts, and the widths used for its suffix.
Restore checks queue order, barriers, source coverage and image counts.
A caption can follow a later paragraph in the paint list.
A table retains its next row and fragment,
plus the available height when the first fragment began partway down a page.
A chapter with paginated footnotes also stores pending note indices and
line positions in citation order. Restore checks those positions against
the confirmed source ranges, including when only note pages remain.
Completed notes need no new shaping. A checksum covers the data.
Use trusted local storage.
Discard an incompatible checkpoint and lay out the chapter again. Bookmarks
and annotations use source selectors independently of these temporary bytes.

Restoring repeats parsing and style resolution and reuses completed pages.
For prose the cursor prepares the interrupted paragraph. For tables it can
remeasure columns, prepare the header and reconstruct the current group of
connected rows. The restored byte positions in each cell must agree with
the saved prefix. Saving a checkpoint costs space proportional to the
prefix and the full text-node table. It is designed for occasional persistence. The CLI's `--resume` option
is a verification probe. It restores each non-final page into a fresh
cursor, continues for one page and repeats. It compares the finished scene
with uninterrupted layout. `flowCheckpointBytes` measures the first save
and `flowResumes` counts actual continuations. Single-page and continuous
layouts have no non-final Flow checkpoint. The separate `resumes` count
covers cuts on the finished scene, including the final cut.

## Coordinates and rendering

Store a finished page in a slot at `page_index * viewport_height` in the
scene. This storage order is independent of physical page progression.
Compose the slot into the host's destination rectangle. Specify left-to-right
or right-to-left spreads independently. Continuous vertical layout grows in
width and the initial vertical-rl viewport starts at `scene.width - width`.

Command boxes and hit-test points are in physical scene coordinates. Upright
cells use vertical shaping and the supplied glyph offsets. Sideways runs use
horizontal shaping and a clockwise quarter turn about
`(text_x, text_baseline)`. The [orientation data](../../book-core/data/unicode/README.md)
selects the default for each grapheme. [Inline horizontal cells](../vertical/README.md)
use `TextAxis::VerticalCombined` with horizontal glyph positions and an
x-only transform about the text origin. A fallback math delimiter can use
`TextAxis::MathStretch` with the same transform. For either axis, scale
glyph origins and outlines once along x by `text_scale_x`. The supplied
boxes already use physical coordinates. See the [reference painter](../../examples/render/painter.cpp).

Scene cache v36 preserves reading order, formula structure, glyph transforms, footnote
placement and page and column ownership. Rebuild older display lists and
incompatible checkpoints from the source. Keep source anchors and quotes.

## Columns on a page

The [column examples and API](../columns/README.md) cover automatic width,
explicit counts, column breaks, sequential fill and page-local balancing.
A single `next()` transaction covers all columns on the page. A new column
can continue a paragraph, table, waiting float or note. Source anchors
survive reflow. Use the scene's `flow_fragments` for physical bounds and
column order, including zero-gap and right-to-left layouts.

## Horizontal mathematics

The [MathML subset](../math/README.md) covers inline expressions and
centered display blocks in horizontal body text. It accepts token rows,
subscripts and superscripts, nested fractions, square and indexed roots
and rectangular matrices. Use a face with OpenType MATH data for script
placement, rule thickness and extensible symbols. The [layout code](../../book-core/src/html_flow_math.cpp)
uses fallback metrics when the primary font lacks a MATH table.

Each formula stays together. Flow remeasures it at a smaller size only
when it cannot fit a fresh column. A short space after prose or beside
a float does not trigger shrinking. `MathExpression::scale` describes a
size adjustment already reflected in the commands. Keep this separate
from the per-command paint transform above.

`Scene::math` retains the author’s alternative text and a preorder tree
of boxes. [`MathNavigator`](../../book-core/include/book/core/html_math.h)
can locate a source token, hit-test a formula and distinguish operands
such as a numerator and denominator. Generated radical signs and rules
contribute no source text. The [sample EPUB](../math/field.md) exercises
selections, reflow, page recovery and cache replay.

Vertical math, right-to-left expressions, formulas inside table cells,
figures, ruby or footnotes and matrices with spanning cells are outside
this subset. Flow rejects unsupported structures and attributes.

## Illustrations across writing modes

The [DOM adapter](../../book-core/src/html_flow_dom.cpp) translates styled
elements into [layout inputs](../../book-core/src/html_flow_model.h).
The page builder operates on these blocks, source spans and resolved media
references. It requests intrinsic sizes through `Platform::image_size` as
needed. The host can abort on a missing resource and retry the page when
the same resource becomes available. A change affecting confirmed pages
requires a new layout and resource revision.

In [vertical text](../vertical/README.md#upright-images), intrinsic width
and height remain physical. Layout uses height for the advance down the
column and width for thickness. The reference renderer paints the original
image upright. Top and bottom are the two inline edges. The first block
edge is on the right for vertical-rl and the left for vertical-lr. Floats
use the top or bottom of the available track. Inline baseline and middle
alignment use the center of the vertical line. Percentage height resolves
against the containing track and percentage width against the page body.

A normal auto-sized figure uses the available track for its caption and
image alignment. A floating figure with no specified size can still shrink
to its contents. The image and caption have separate insets. Auto margins
on the inline axis distribute spare space after fitting the picture.

- A block image, inline `<svg>` or a `figure` containing one or more images or
  `<svg>` elements (up to 16) and an optional leading or trailing `figcaption` normally stays
  together. The caption is broken at its actual width.
  If the unit fits on a fresh page, the cursor can defer it intact. When
  the pictures are too tall even there, they scale down proportionally together
  after reserving the caption, padding and margins. Text keeps its font size.
  In a multi-block float, the engine also reserves space for sibling text,
  borders and gaps. All block images in the float share the remaining block
  extent in proportion to their sizes after inline and CSS constraints.
  If a full caption leaves no space for the pictures on a fresh track,
  a normal or floating figure splits at caption line boundaries. The group appears
  once, with the last lines of a leading caption or the first lines of a
  trailing caption. The cursor reconstructs the split from the source atom
  offset on resume. A track must have room for at least
  one caption line alongside the group and its box spacing. A leading caption
  is painted before the images, including when the figure is inside a float.
  Restart validation follows that order at a page break after the figure.
- Left and right floats exclude their margin boxes across paragraphs.
  [Float bands](../../book-core/src/html_flow_floats.h) track both edges
  independently, including `clear` and competing floats. The layout can also
  float a short text block or a leading span. A float encountered after text
  starts a separate, unindented continuation. The preceding line cannot be
  refilled around this float.
- A floating figure with a split caption stays at the source cursor.
  Each fragment occupies its own exclusion band on the requested side.
  Following prose can wrap beside the final fragment. Earlier fragments
  finish their tracks before later prose starts. A plain text float or
  multi-block sidebar that cannot fit a fresh track also continues at line
  or child boundaries. For tall sidebars the cursor retains one measured
  plan, moves whole children where possible and splits oversized text and
  captions. Each track scales its pictures together. A checkpoint stores
  the next fragment ordinal for a sidebar and the source atom for a plain
  text float or figure. Cold resume checks painted text and image occurrences
  against that frontier. Nested floats, tables and perpendicular writing
  inside the sidebar remain outside this model.
- When a whole float would cross a sheet edge, [the queue](../../book-core/src/html_flow_deferred.h)
  holds up to 64 figures in source order. Normal prose can use the remaining
  space. At capacity a further figure waits at the source cursor. Matching
  clearance, forced breaks, block illustrations and tables stop overtaking.
  An opposing clear may pass a pending float. A new sheet places queued
  figures before laying out prose. A confirmed line keeps its break even
  when the next lines of the same paragraph must wrap around a figure.
  The solver retains the recent hyphenation history and applies an indent
  only at the start of the paragraph. While an exclusion is pending, the
  live cursor can reuse one unbroken paragraph with up to 4,096 items and
  4,096 cells. This shares the shaped glyphs and retains the discretionary
  break measures. A larger paragraph or a cold cursor reconstructs those
  inputs from the source. Both paths use the same shaping budget and
  checkpoint format. Use source positions for search,
  selection and reading order across the resulting paint order.
- An image starting in a padded paragraph accounts for the top inset when
  sizing against a fresh sheet. Once prose has begun, the continuation
  does not repeat that padding. A standalone image's exclusion tracks its
  final scaled width. A fixed-width figure keeps its own caption measure.
- Both paragraph strategies accept a prefix of up to 4,096 varying line
  widths. Initial widths use the paragraph leading. Up to two revisions
  account for actual line heights and widow/orphan decisions. Each pass
  checks the complete line box. A line that needs more width moves down
  to available space or waits for another page.
- Inline images participate in line height and baseline calculations.
  Supported alignments are `baseline`, `middle`, `text-top` and
  `text-bottom`. Both specified and intrinsic dimensions are resolved before
  fitting the image. The height budget includes the surrounding text.

The [illustrated EPUB](../illustrated/README.md) exercises both strategies
and page recovery. The [browser comparison](../layout/README.md) checks
related geometry on continuous content. The two suites measure different
behaviors.

## Horizontal and vertical tables

The [table pager](../../book-core/src/html_flow_table.cpp) accepts a logical
grid of text cells in `horizontal-tb`, `vertical-rl` and `vertical-lr`. It
resolves column constraints along the inline axis once per table, typesets
the header and retains only the connected group of rows currently needed
for body content. A group can include multiple rows linked by row spans.
The same shaper and paragraph strategies serve cells and ordinary prose,
including paired ruby and `text-combine-upright` in vertical cells.
In vertical tables CSS `height` sizes inline column tracks, CSS `width`
sets minimum row thickness, physical borders and padding map to their
corresponding logical edges, `border-spacing` keeps its CSS Writing Modes
meaning (first length between columns, second between rows) and
`caption-side: top` places the caption at the block start of the table.

- Explicit-width fixed tables use column and first-row hints. Automatic
  tables account for cell insets, indivisible content, break opportunities,
  unwrapped widths and spanning cells. Surplus width follows the relative
  preferred widths of unconstrained columns. Automatic width measurement
  can depend on the final row. Bounded caches reuse only width results,
  preserving a distinct source range for each occurrence.
- The pager keeps fitting rows together. An oversized row can start in
  leftover space if each cell can begin with enough complete lines.
  The cells then advance independently. Vertical alignment uses the
  available space across the row fragments. Forced breaks on rows and
  groups take effect in paged mode. A minimum height larger than the
  empty page cannot generate an unbounded stream of empty fragments.
- A leading `thead` appears once as real source content. On continuation
  pages it repeats as generated paint where space permits, with
  `text_node`, `source_begin` and `source_end` all zero. When the header
  would starve the body, the body takes priority. A `tfoot` appears once
  in document order. Continuous mode paints only the original rows.
- Each named row or cell anchors its first visible fragment. A spanning
  cell retains its column across pages. Later pages never extend earlier
  geometry. Copy, search and quote recovery use DOM order even when text
  in adjacent columns finishes in a different physical order. Copy keeps
  the author's original whitespace between cells.
- The DOM adapter accepts up to 4,096 rows and 256 columns per table and
  65,536 actual cells per chapter. An expanded connected group is bounded
  at 65,536 cell slots. A fragmented row is capped at 65,535 fragments
  and 1,048,576 cell slices. Oversized unbreakable content can fail
  explicitly. The table must have room for one line of its content.
- The subset includes top and bottom captions, horizontal RTL grids, `colgroup`,
  positive column spans, row spans including zero through the end of the group,
  solid colors and solid cell rules. The outer frame is represented by perimeter cells.
  Collapsed borders select the widest solid rule on a connected edge.
  Full CSS border conflict resolution, nested tables, image cells,
  page-local notes inside cells, vertical RTL grids and
  mixed writing modes inside tables are outside the subset. Tables clear
  preceding floats.

See the [table EPUB and browser checks](../tables/README.md) and the
[vertical table checks](../vertical/tables.py) for the copy, checkpoint,
viewport, multi-column and continuous-layout tests.

## Local footnotes and links

In horizontal or vertical text, use a text link with `epub:type="noteref"` or
`role="doc-noteref"` and a literal `href="#id"`. Its target must be a
top-level `aside`, `section`, `div` or `p` marked `epub:type="footnote"`
or `role="doc-footnote"`. The target accepts inline text or a sequence of
paragraphs. Plain links and repeat citations can navigate to the same
target. Only the first typed citation reserves space. Unreferenced notes
stay in document order. Continuous mode keeps every note in its original
position.

Notes occupy the block end of each column, at the bottom in horizontal
text, on the left in vertical-rl and on the right in vertical-lr. The
[vertical suite](../vertical/notes.py) follows both links, checks the
letter against the original XHTML and restores a quote after reflow.

The line breaker prefers to keep the reference with the preceding text.
Each candidate line must leave room for its new notes and respect the
bottom of any float. A widow or orphan adjustment also removes reservations
for the displaced lines. No confirmed page is opened again. Each active
note gets a first line before extra lines are distributed. The initial
allocation shares the available page between body and notes. If figures
are waiting, carried notes reserve their first lines before the figures
are placed. The notes then share the remaining height with prose. If even
the first waiting figure cannot fit with those lines, the notes advance
before any new calls are admitted. A compact
note fitting within half a fresh page can move with its call to stay
whole. After fitting the body, spare space returns to the notes. Breaks
honor whole lines, paragraph spacing and, where feasible, widows and
orphans. Paragraph top and bottom padding and solid rules travel with
their respective edges. A continuation can occupy a sheet by itself.

On a sheet too small for a call and a note line together, the call advances
and its note can start on the next sheet. An individual note line taller
than a whole sheet fails when its paragraph is measured. A trial has at
most 128 active targets. Pending and candidate notes have a combined budget
of 500,000 measured lines and commands. The display list has a separate
global command bound.

The pager prepares whole paragraphs through the first one that extends
beyond a full sheet from the current note position. This lookahead lets
the body give unused space back to the notes without shaping the whole
tail. Confirmed fragments release their temporary paint commands.
Restoring a partially consumed note rebuilds the prefix through the active
window to verify its line count and source offsets. A single long paragraph
can still affect latency. The entire chapter is parsed and styled up front.

Use `Scene.links` and `Scene.anchors` for navigation. Each link keeps the
author's href and its visible hit regions. A note's first fragment owns its
target id and a UTF-8 preview of up to 64 KiB. Use the source ranges for
the full text. DOM order still governs search and copy, even when commands
appear out of order across sheets. `Scene.footnotes_in_flow` tells the
compositor the local notes already occupy space. Its `PageSlice::footnotes`
list counts only additional fragments requested by the rich path.

Use the [footnote samples](../footnotes/README.md) to test both reading
modes. Nested notes, citations inside tables or figures, forced page
breaks inside promoted notes and mixed writing modes are outside this path.
A cross-document href is preserved for the host. Automatic placement
requires a local target.

## Keeping content together

In paged mode the Flow user-agent stylesheet gives headings and table
captions `break-after: avoid` and `break-inside: avoid`. The usual cascade
applies. An author can use `break-after: auto` on a heading or force a new
page for the following paragraph. A forced break wins over either neighbor's
avoid request. The rich layout path retains its own defaults.

The current page can retreat to a break before the group or to a legal
line inside a long paragraph. Moving the end of a paragraph also shortens
its anchor and releases note reservations for moved citations. Link regions
are built from the confirmed text. Empty bookmarks and intervening floating
figures do not count as the start of prose. At a protected page opening,
a float blocking all prose can be deferred in one extra attempt.
An oversized group can relax its constraints. The cursor never reopens
a confirmed page. See the [short heading tests](../headings/README.md).

## Content slots and physical pages

`FlowCursor::pages_emitted()` counts content slots. Use `PaginationCursor`
on the finished scene to count or present physical pages. A preview can
paginate the first committed slot with the same configuration. A cursor
borrows a fixed scene, so destroy it before advancing Flow. Keep the
configured viewport height equal to the slot height, with content insets
already laid out by Flow. Cached content can be reused with a different
binding. Create a fresh physical page map when the progression or first
side changes.

| CSS request | Left-to-right progression | Right-to-left progression |
|---|---|---|
| `left` | Left | Left |
| `right` | Right | Right |
| `recto` | Right | Left |
| `verso` | Left | Right |

The host supplies the starting side, independently of text direction and
writing mode. At a shared boundary the later forced rule wins, including an
ordinary `page` after a side request. This covers block boundaries and table
rows and groups. An interrupted row or paragraph consumes its opening
request just once. Previously queued figures and pending notes finish
before a named opening. A physical blank consumes no source and creates
no commands, links or anchors. There is no trailing parity spacer.
Continuous Flow ignores side and page requests. The [EPUB spread
tests](../sides/README.md) cover both reading directions and both first sides.

## Scope and known limits

- Alongside the horizontal and vertical media, inline `<svg>` and tables above,
  the body accepts headings, paragraphs, `<pre>` blocks, `<nav>`, lists
  (`ul`, `ol`, `li`, `dl`, `dt`, `dd`) and nested `div`, `main`, `article`,
  `section`, `blockquote`, `header`, `footer` and `aside` elements.
  List markers paint as generated non-source text (`text_node == 0`) so copy,
  search and quotes retain only author text; `list-style-image` is rejected.
  Supported inlines include text spans, `code`/`kbd`/`samp`/`tt`, basic emphasis,
  `br`, grouped bases and paired ruby with one annotation per base.
  Horizontal paragraphs also support mixed-direction text, including
  `bdi` and `bdo`. Single-block and multi-block orthogonal writing-mode
  containers (e.g. `vertical-rl` or `vertical-lr` inside `horizontal-tb`, or
  `horizontal-tb` inside vertical) use their own
  logical axes and project glyphs, ruby, backgrounds, decorations and links
  into physical coordinates. Blocks switching between vertical-rl and
  vertical-lr keep the same inline track and reverse column progression
  within the block. Oversized blocks split at line boundaries. Strip
  breaks respect widows, orphans and break-inside where space permits.
  A cursor reuses one local plan across pages and releases committed paint
  after the page survives retries. Preparing the first strip still requires
  shaping the mixed block up to its next forced boundary.
  Auto-sized containers retain child paragraphs even without any padding or
  explicit height. Orthogonal lines in continuous mode use the initial
  viewport when no inline size is specified. Center and end alignment use
  the final inline measure. In paged mode, forced page breaks between child
  paragraphs, including named sides, are resolved by the parent pager.
  Column breaks apply when the parent has multiple columns.
  Nested tables, figures, media or formulas inside
  an orthogonal container, floats inside floats and complex ruby require other
  layout support. Hosts can use `book/core/html_layout.h` (`layout_auto`) to
  prefer Flow. A Rich retry requires a horizontal document and an explicit
  capability rejection. Invalid arguments, limits and cancellation propagate.
- It uses resolved fonts, colors, body/block/enclosure/inline solid
  backgrounds, horizontal and vertical text decorations (`underline`,
  `line-through`, `overline` emitted as `CommandKind::TextDecoration`), body
  insets, block spacing, leading, first-line indentation and font-native
  OpenType CJK half-width punctuation compression (`halt` in horizontal,
  `vhal` in vertical). Gradients/image backgrounds, full margin collapsing,
  multi-level ruby and inter-character ruby are outside this path.
  Ordinary whitespace collapses and real source bytes remain addressable;
  `white-space: pre`, `pre-wrap`, `pre-line` and `nowrap` are supported while
  wrapping oversized unbroken runs safely at grapheme boundaries.
  `::first-line`, `::first-letter` and non-static positioning are rejected. An explicit reader writing mode
  overrides the root writing mode independently of the text direction.
- Bidi runs are ordered for each line, including sideways runs in vertical text. Directional controls for
  styled spans are analysis inputs only. Commands retain logical source
  order and the original UTF-8 ranges. Contextual shaping can see through
  a color change in a joining sequence.
- Strict Unicode opportunities and [language-specific discretionary
  breaks](../typography/README.md) feed both strategies. The paragraph
  optimizer considers spacing, consecutive hyphens and the final line.
  Unbreakable oversized words can wrap at grapheme boundaries.
  A single cell or ruby group that cannot fit raises an error.
- In paged mode, widows and orphans constrain each paragraph fragment.
  A block with break-inside: avoid can move to a fresh page. If a full
  page cannot meet the constraints, the cursor relaxes them to ensure
  progress. Forced breaks before and after blocks start new pages.
- Paragraphs are bounded at 256 KiB, shaping at 500,000 cells and paginated
  output at 65,535 pages, subject to the scene cache's independent limits.
- The document tree and paragraph inputs are built for the entire chapter
  before rendering. Only shaping and page placement are incremental. The
  benchmark measures that distinction separately. Continuous mode emits one
  complete scrolling surface in a single call.

## Reproduction

Run the [fixture checks](README.md) and the following commands from ReaderCore.

```sh
ctest --test-dir build-reference -R 'flow|footnotes|vertical|math|plate|updates|experiments' --output-on-failure
python3 conformance/experiments/tail_benchmark.py build-reference/examples/reader-render \
    --samples 20 --out build-reference/tail
```

Cross-device checks compare source order, reading positions, annotations,
clipping and relationships between content. Exact replay comparisons use
an identical font set, engine, resource snapshot, layout and renderer.
