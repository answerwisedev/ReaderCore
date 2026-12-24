# BookCore

`BookCore` is the platform-independent document, layout, pagination, and interaction core for the reader. EPUB and Kindle publications share the HTML publication adapter, while the core model remains format-neutral so that PDF, CBZ, plain text, and future book formats can share the same reading and annotation contracts.

## Module boundaries

### Fixed-layout EPUB

Use [epub_fixed.h](include/book/core/epub_fixed.h) for pre-paginated
spine items. A `RenditionPlan` groups the book's pages for a viewport.
`layout_fixed_page` lays each document out in its own coordinates.
`FixedViewIndex` maps display positions and selections back to each source.
See the [illustrated spread and C++ example](../conformance/fixed/README.md)
for sizing, clipping and object lifetimes.

### Reading order

Override `Platform::wants_reading_order()` to collect a chapter's headings,
links, illustration labels, language changes and text sources during layout.
Use [ReadingIndex](include/book/core/html_reading.h) to navigate by ID,
choose which annotations to read and map speech offsets to the original
UTF-8 text. The [sample EPUB and host example](../conformance/reading/README.md)
show how to highlight text after a change in type size.

### EPUB media overlays

[MediaOverlay and OverlayTimeline](include/book/core/epub_media_overlay.h)
load SMIL on demand, preserve nested sequences and map between the playback
timeline and offsets in individual recordings. These APIs also build with
the HTML and text engines disabled. Use
[OverlayTextIndex](include/book/core/epub_overlay_index.h) on a scene with
reading order to locate a timed passage or seek from a text selection.
See [The Night Post](../conformance/overlays/README.md) for playback and tests.

### Experimental layout paths

See [finite pages](../conformance/experiments/pages.md) for vertical text,
ruby, horizontal illustrated pages, selection, cancellation and resuming
from a local checkpoint. The [illustrated sample](../conformance/illustrated/README.md)
shows line widths changing around images and captions at page boundaries.
The [table sample](../conformance/tables/README.md) tests continuation of
large rows, generated headings and selection in adjacent columns.
The [footnote sample](../conformance/footnotes/README.md) exercises the
space reserved by local citations, page-bottom continuations and return
links. The [column gallery](../conformance/columns/README.md) compares
sequential and balanced tracks within the same page. The [vertical samples](../conformance/vertical/README.md)
cover inline horizontal text, punctuation, annotation and selection.
The [MathML sample](../conformance/math/README.md) uses horizontal text
to lay out inline and display equations. [`MathNavigator`](include/book/core/html_math.h)
maps operands to UTF-8 source ranges and handles taps on formula boxes.

Scene cache v36 adds optional reading order and retains formula trees,
`TextAxis::MathStretch`, glyph scales, local note placement and column ownership.
Rebuild older snapshots from the publication and recompile hosts against
the new headers. The [reference painter](../examples/render/painter.h)
shows how to scale a fallback delimiter around its text origin.

[Chapter pagination](../conformance/experiments/pagination.md) covers
the independent slicing cursor, local note continuation and standalone
illustrations. The two original EPUB fixtures are built offline.

### Kindle publication normalization

`mobi_publication.h` reconstructs MOBI, AZW and AZW3 directly into a persistent
BookCore publication directory. It does not create an intermediate `.epub` ZIP.
The directory contains the package metadata and HTML/media resources required by
the existing EPUB/HTML reader, so layout, navigation, reading positions and
portable text-quote annotations keep one implementation.

Generated spine and resource hrefs are deterministic (`partNNNNN`, `flowNNNNN`
and `resourceNNNNN`). Re-importing identical source bytes therefore preserves the
`bookId + spineHref + selector` identity used by progress and annotation storage.
Extraction is bounded and transactional: the target must not exist, limits are
checked before publication, and a failed write removes the partial directory.
The embedded C parser is compiled as the isolated `bookcore_mobi` target; its old
Android library, command-line tools and separate JNI bridge are not part of the
application graph.

### Table row baselines

Rows share a measured first-line baseline, including mixed fonts, inline images,
nested tables and first-row alignment of rowspan cells. Optional in-flow queries
distinguish an empty block from a real line/table row; empty cells synthesize
their bottom content edge. Row minimums include both the above-baseline extent
and displaced content below it. Spans include actual internal spacing/collapsed
overlaps. Alignment translates content, not borders, and resets each layout pass.
This remains a horizontal subset. Completed HTML layout now exports row-edge
fragmentation opportunities. An edge crossed by `rowspan` is retained only when
every crossing cell has an internal line/block boundary at that exact y and is
then marked `Avoid`, so a fitting span remains together while an oversized span
can continue safely. Header and footer bands are independently optional. Authored
`thead`/`tfoot` geometry and globally legal continuation positions are retained in
scene wire 18 together with the table's exact horizontal clip. Headerless tables
therefore remain continuable, and a footer-only table may repeat its footer without
inventing a header. A nested table's locally safe edge is published only when it
also survives the enclosing document's all-covering-cells intersection. The portable page map
reserves their page space, while `compose_page` turns one slice into ordered body,
header, footer and exact collapsed-border edge source/destination rectangles without
cloning commands or rasterizing the page. A fragment-edge repair replays the
original resolved border path, style, color and width; it never synthesizes a
generic line. Within each body-row band, BookCore intersects the internal
boundaries of every covering cell, including rowspans which originated earlier;
only the common positions may continue and repeat a header. Separate-border edge
handling intentionally needs no synthetic edge repair: a row boundary preserves
its authored `border-spacing`, a repeated band carries its own complete cell border,
and an internal oversized-row continuation keeps the real vertical side borders
through ordinary clipped display-list replay. The final fixed-page presenter remains
future work.
`ContinuousPageStepIndex` retains only a completed scene's validated legal
boundaries; repeated live-origin page actions are O(log n + visible boundaries)
and do not rescan or retain the chapter display list.
Intrinsically wide tables keep their readable width and export a neutral clipped
horizontal viewport rather than being compressed to the chapter width.
The Android adapter performs dynamic horizontal command culling against that
viewport before Canvas replay; this is a host-side replay optimization and does
not create a second table layout or change the portable scene/cache format.

Balanced multi-column boxes also expose portable page boundaries without copying
or reflowing their contents. BookCore projects source-flow line/block boundaries
into each visual column and intersects them at a common page-local y. Only a y
which is legal in every column still carrying content is exported, and it is
`Avoid` so a box which fits a fresh viewport remains whole. Projected float bands
veto cuts through atomic floated content. A table fully contained by one column
keeps its projected continuation context; an unsplit table context is suppressed
when the table itself crosses a column boundary. The extraction is sorted and
bounded rather than scanning every source edge once per column.

Horizontal flex lines now use the same all-covering-content rule. A candidate y
inside a `row`/`row-reverse` line remains selectable only when every flex item
crossed there exposes an exact internal line/block boundary. Common positions are
`Avoid`; a position contributed by only one still-overlapping sibling is retained
as `Prohibit`, so it describes a protected run but can never become a page target.
After a shorter item ends, the taller item may continue at its own certified edges.
Wrapped flex lines and flex regions projected through multi-column layout retain
the same contract. Coverage range additions plus binary matching avoid a
candidate-by-item scan.

HTML captions default to centered text; author declarations still win and generic
CSS table-caption boxes retain normal inheritance. HTML headers center only when
the parent's computed alignment is the initial `start` and the header has no
cascaded alignment declaration. Non-initial parent alignment, author declarations
and presentational hints win; `text-align:unset` inherits and `initial` retains
`start`. Ordinary data/generic CSS cells are unchanged. Element IDs on ordinary inline
boxes use the union of laid-out border-box fragments, including wrapped/baseline
movement and one relative translation. Block/cell IDs retain content-box geometry.
The request-local fragment scratch is reused across IDs. This scroll-target union
does not replace glyph-cluster selection geometry or create selectable text.

### Decorating-box origins

Applied decorations are independent of the leaf's shaping font. Computed CSS
retains at most 64 originating boxes, with non-inherited line/style/color/
thickness and separately inherited underline-position/offset and skip-ink.
Explicit `inherit` still sees longhands on a parent with no local line. Inline
line layout resolves each origin's baseline and the maximum baseline-aligned
ascent/descent per line; superscript/subscript descendants do not distort the
ancestor, while a superscript's own line moves with its baseline. Strike-through
can adapt to ordinary descendant sizes without following superscript metrics.
Atomic/out-of-flow contents and ruby annotations do not receive ancestor lines.

Fragments store text-box-relative baseline offsets, not document coordinates.
Paint uses the actual leaf font and baseline for skip-ink outlines, and the
origin's style/currentColor for the line. Origin identity prevents unrelated
boxes from sharing wave/dash phase; identities are transient and never stored
in scene wire 10. Runtime schema 57 invalidates preceding layouts. Relative
inline translation is applied once, including wrapped/intrinsic re-layout.
Descendant horizontal inline padding/border/margin intervals now have independent
non-text paint spans: ancestor lines cover them while a box's own line skips
its edges. Wrapped continuations do not repeat the endpoints. Empty in-flow
geometry has a bidi-analysis-only token and is a shaping boundary, including
hidden/empty descendants; there are no phantom selectable glyphs. Spans share
the affected box's relative translation, shadows, visibility and opacity group.
Negative-margin overlap, exhaustive bidi/anonymous-box cases, vertical propagation
and emphasis shadows remain partial; this is not full browser conformance.

Canonical text-font handles omit decoration/emphasis paint fields, retaining
family, size, style/synthesis, features and letter/word spacing. Thus a color
span, an applied ancestor underline or an independent child line does not break
same-font ligature/Arabic shaping. Original CSS paint handles still identify
origin styles and emphasis; their computed longhands remain available to inherit.

### Text paint phases and padding-edge overflow

The shared HTML painter owns underline/overline/text/emphasis/strike-through
ordering and smooth wavy decoration paths, including cubic shadow translation
and continuous phase through skip-ink gaps. Its transient text phase is not a
new wire field: scene wire 10 records final paint order and portable path verbs.
Runtime schema 47 introduced that geometry/order change. Clip, opacity
and background commands are ordering barriers; source anchors and advances do
not depend on decoration paint order.

Overflow clipping receives both the padding box and the outer border contour.
It reuses background clipping's normalize-before-inset radius calculation instead
of clipping descendants to the content box. The host remains a path executor,
not a second CSS geometry implementation. Full vertical writing, per-axis
overflow and exhaustive decoration propagation remain outside this milestone.

### WOFF container normalization

`font_woff.h` decodes WOFF 1.0 into a caller-owned, bounded SFNT buffer, independent
of any platform font loader or EPUB parser. Header/directory size, input/output
budgets, overlap, alignment, padding and optional block positions are checked
before inflation. The decoder preserves font-table bytes/physical order and
rebuilds sorted SFNT directory/search fields. Metadata/private contents are not
interpreted. Pinned, isolated zlib supplies only the inflater; FreeType's own
optional compression discovery stays disabled.

Hosts deobfuscate EPUB embedding first and keep the resulting immutable SFNT
bytes identical for measurement and drawing. A decode failure must not publish
the partially written output. There is no font installation or source rewrite.
`decode_woff2` reconstructs WOFF 2.0 into an owned, bounded SFNT/TTC buffer. The
pinned Google decoder/Brotli handle transformed glyf/loca/hmtx and ordinary CFF
tables. Table/collection counts and the Brotli transform stream are checked before
allocation; actual output has a caller-supplied remaining-document limit capped
at 16 MiB. Reference-only totalSfntSize/transformed origLength never drive
allocation. Brotli consumes the complete declared stream, has bounded scratch,
and impossible simple-glyph point counts fail before point-buffer allocation.
No compression-ratio heuristic rejects otherwise bounded data. Exhaustive font
table sanitization/fuzzing and CSS collection fragment selection remain pending.

### EPUB font embedding transformation

`font_obfuscation.h` provides a file-independent, bounded-prefix transformation
for the two public EPUB embedding schemes: IDPF (SHA-1 of the UTF-8 unique
identifier after removing XML whitespace, first 1040 bytes) and Adobe (UUID
bytes in network order, first 1024 bytes). Algorithm and identifier are validated
before modifying the supplied span. The host chooses metadata identifiers and
resolves resources; this API does not parse a publication, write font files,
handle DRM or introduce an EPUB-specific layout model. The Android host supplies
the restored bytes to both the existing shared text engine and native raster
adapter. The standalone test covers known SHA-1/UUID vectors, short inputs,
prefix boundaries, reversibility and rejection without mutation.

### Active continuous HTML/CSS path

Font style and an authored oblique angle are one inherited computed property.
Literal angle units and font shorthand resolve in the shared CSS parser; the
exact float bits participate in font identity. `Platform::font_with_style`
passes angle metadata to capable hosts and neutral scene wire 7 retains it for
replay. Style metadata now also carries author synthesis permissions, including
italic-vs-oblique fallback, in scene wire 8. A legacy host implementing only
`font` keeps its existing metrics, but must implement the style-aware callback
to paint custom slopes and honor permissions. This is glyph
ink metadata, not a page rotation or a change to shaping/selection advances.

Scene wire 9 additionally retains normalized `@font-face` Unicode intervals.
The shared parser accepts singleton/interval/trailing-wildcard forms, applies
last-valid descriptor overrides and preserves comment/whitespace boundaries.
The shared text engine intersects selection-only coverage with actual cmap for
whole graphemes, without changing shared FreeType state or glyph ink. Composite
font adapters must use matched style groups, reverse declaration order, lazy
uncovered-text demand and a final unrestricted last-resort face. The Android
adapter now implements that path; first-available U+0020 faces still supply font
relative metrics. This is not complete CSS Fonts conformance or all combining/
variation-selector matching; variable author descriptor ranges remain pending.

Scene wire 10 appends `TextDecorationShadow`: shared underline/overline/strike
stroke geometry, translated skip-ink gaps, dashes/caps, blur and expanded ink
bounds. Hosts paint that path, rather than reshaping text or using platform
underline flags. It has no selectable text source or font handle. A transient
layer rank keeps segmented text shadows back-to-front before serialization;
the finished command order is authoritative on replay. Stroke-band outline
queries are memoized within one fragment across all shadow layers. This does
not change shaping, continuous document height or source anchors. Emphasis-mark
shadows and exhaustive decorating-box propagation/order remain incomplete.

`include/book/core/html_document.h` is the new raw-single-file boundary.
`html::layout` takes original UTF-8 XHTML, its base path, viewport and
platform callbacks for font metrics/resources. C++ performs HTML/CSS parsing
and continuous layout with styles from an isolated, pinned litehtml parser, then emits
draw commands. No pagination or EPUB package management is involved.
The host may pass the EPUB package's first `dc:language` as a fallback for
line breaking, shaping and platform-font matching. A chapter root
`lang`/`xml:lang` overrides it; when neither is present BookCore uses `und`
instead of inventing a locale.

This is a browser-style pipeline rather than a direct DOM painter: parsed DOM
and stylesheet rules produce computed styles, formatting boxes and laid-out
fragments before paint-order commands are emitted. Every decoded DOM Text node
now has a document-local stable id. Selectable text commands and shaped glyph
clusters address UTF-8 byte ranges in that node, including after internal word,
grapheme and `::first-letter` splitting. Generated marker/emphasis content uses
node id zero and is deliberately non-selectable. The same semantic snapshot is
stored in the versioned scene cache, so process restore does not invent new
selection anchors.

Post-layout element IDs/legacy anchor names and link fragment boxes are also
stored in that snapshot. They drive exact TOC fragments, internal navigation and
EPUB 2/3/Duokan footnote popups without asking the platform to inspect HTML.
Duokan references without `href` can store their body in a child image's `alt`.
These expose a generated `#bookcore-inline-note-N` link and an `ElementAnchor`
with decoded `footnote_text`. Generated IDs avoid authored IDs/names and remain
stable across viewport widths. Native adapters preview this text without an
open-original action, because there is no separate source body. Scene-cache
version 24 invalidates older snapshots that lack these interactions.
Unicode 17 UAX #29 word ranges are derived from the same stable text nodes and
provide whole-word initial selection while endpoint dragging remains caret-level.
The Android continuous-reader adapter projects long selections through a
viewport-bounded vertical query while retaining the complete DOM range. Edge
dragging scrolls the viewport frame-by-frame and re-hit-tests the moving endpoint;
release/cancel stops immediately and never crosses the active spine boundary.
Caret lookup maps are lazy so this interaction optimization does not add work to
ordinary chapter opening.

The active CSS contract is versioned in `docs/bookcore-css-profile-1.md`.
Common WebKit/Gecko aliases found in older EPUBs are canonicalized before the
cascade. Unknown author properties are no longer silently treated as supported:
the scene contains one deduplicated diagnostic per unsupported property.

Android Canvas/HWUI remains the active raster backend, but it no longer has to
reshape supported system-generic text. The core builds a shared FreeType 2.14.3
+ HarfBuzz 14.5.0 text service
(`text_engine.h`). It loads byte-backed TTF/OTF/TTC faces, reports y-down font
metrics, shapes horizontal/RTL/vertical runs, retains UTF-8 source ranges for
every glyph cluster, and exposes nominal/variation-glyph coverage for the future
fallback resolver. For CSS generic and successfully loaded document fonts,
including nonzero tracking, the active HTML measurer and DisplayList consume the
same itemized HarfBuzz result. Each neutral glyph run carries its font resource/TTC index/axes,
glyph IDs, positions, advances, direction and absolute UTF-8 anchors. Android 12+
paints those IDs with `Canvas.drawGlyphs`; it does not call `drawText` to reshape
them. This establishes one layout/paint geometry contract, not pixel-identical
rasterization across platforms. EPUB `@font-face` files now enter
the same pipeline through a bounded document registry. A shaping miss requests
later book URL/exact local/named-system families in author order before matched system
fallback, lazily and without splitting graphemes; the host supplies resources,
while shared TextItemizer retains shaping and source geometry. Installed local
faces reuse their trusted host file/TTC index and the immutable native system
registry; EPUB resources stay document-scoped. Named installed faces also retain
the active axes discovered by the platform adapter. The bundled hb-ft build
enables its supported FreeType variation synchronization, and independent direct
FT metrics verify that wdth actually changes advances rather than merely being
stored in descriptors. Generic chains remain platform-resolved. Missing
bold/italic on primary or later author URL/exact-local/named-installed faces
now retains shared shaping and actual face metadata; author permissions affect
per-run ink and decoration queries rather than substituting glyph geometry.
All internal installed-family script chains, author variable descriptors,
color/bitmap synthesis and CSS unicode-range composites remain unfinished.
Ordered OpenType controls from `font-kerning`,
`font-variant-ligatures`, tracking suppression and `font-feature-settings` are
resolved in C++, carried by the platform-neutral font definition, included in
the shaping cache key and replayed from the scene cache. User fonts and
broader font-variant synthesis retain transitional pieces until their
resource/positioning contracts are represented without changing CSS behavior.
Adjacent horizontal inline fragments with identical shaping properties are
itemized as one bounded run even when paint-only styles differ. Geometry,
`vertical-align`, font and bidi isolation/override boundaries still terminate
that run; projected fragment widths and glyph anchors remain tied to their
original decoded DOM text nodes. A ligature which crosses a paint boundary is
owned and painted by the fragment containing its first cluster, matching
Chromium. Later fragments explicitly retain an "already shaped" marker even
when their projected glyph list is empty, so hosts must not reshape and paint
their source text a second time.
Author mode uses original CSS with
ordinary engine UA defaults and no Javascript injection. A separate optional
reader-origin stylesheet can override typography/theme settings without rewriting
the extracted book; the empty reader style is byte-for-byte compatible with the
original author-mode entry point.
The core also builds SheenBidi 3.0.0 / Unicode 17 behind `bidi_engine.h`.
It owns immutable UTF-8 paragraph analysis, returns line-specific visual runs,
embedding levels, bracket mirrors and ISO 15924 script runs while keeping all
positions as source byte ranges. This is deliberately performed after a line
range is chosen, so UAX #9 L1-L2 can be applied correctly. The conservative
system-generic HTML path now consumes it; complete bidi block layout and vertical
writing remain separate unfinished layout work.
`text_itemizer.h` now joins these previously separate services. For a selected
line it intersects visual bidi runs, resolved ISO 15924 scripts and grapheme-safe
font runs, then emits HarfBuzz glyph runs in paint order while every glyph keeps
an absolute UTF-8 source range. The caller may supply an ordered coverage cascade
or authoritative font-selection runs from a platform/EPUB font registry. The
latter is required to preserve locale-sensitive OEM fallback instead of assuming
that one global cascade order is correct for every script. It is now the active
measurement and display source for the conservative system-generic HTML path
described above. Font buffers are shareable across faces and TTC indexes, and
matched variable-font axes are retained when a face is created.
C++ also parses original font-face descriptors and sends ordered font sources
and family lists through the platform-neutral boundary. Android performs bounded,
document-local TTF/OTF loading; this does not yet cover all CSS Fonts features.
The portable `fonts::local_names` reader accepts a bounded SFNT/TTC byte buffer
and collection index, returning full/PostScript face names for exact CSS local()
matching. It validates name-table offsets and UTF-16, prefers US English full
names, and does not guess family/style aliases. Platform adapters enumerate
installed files and instantiate only matched faces. Legacy non-Unicode names
(except ASCII Mac Roman) and variable-font named instances are not implemented.
`include/book/core/svg.h` isolates portable SVG parsing/rasterization with host
image callbacks. HTML rounded backgrounds, border rings/line patterns and clip
curves are computed in C++ and emitted as neutral path commands; native hosts
draw them without importing litehtml types. This includes portable box-shadow
mask paths, spread-adjusted radii and knockout
clips around border/padding edges; hosts apply Gaussian blur during painting.
Horizontal LTR inline decorations use the default slice model: backgrounds,
borders and shadows are computed on a joined box and clipped into line fragments.
Tile enumeration is limited to the fragment window. Inline margins stay outside
the painted border box. Clone mode, bidi/vertical fragmentation and complex table
interactions remain incomplete.
Collapsed-table border candidates are resolved at grid construction in C++,
with half-border render insets shared by measurement and painting. The table
owns the resulting segments, avoiding last-cell-wins painting. Original column
metadata is retained, and mixed row/column spans occupy every covered slot.
Table width respects the author box model without subtracting margins or border
insets twice. Columns with zero min-to-max flexibility receive proportional
surplus (equal if all intrinsic widths are zero). Block-content cells, including
nested tables, align within the final row/span height without moving their border.
This is the current horizontal LTR path, not complete CSS Tables support.
Table typography inherits its containing author style, including size, weight
and slant, through captions, row groups and nested tables. The default `th`
bold rule and explicit author table/cell overrides remain. UA font resets meant
only for HTML quirks mode are not applied to EPUB/standards content; em-based
cell dimensions and intrinsic measurement use that same inherited font.
Legacy document-mode/quirks emulation is not part of this reader profile.
Table captions contribute their min-content outer width to auto and specified
grid widths, including nested tables. Breakable captions remain wrapped rather
than forcing max-content width. The immutable render tree memoizes caption
intrinsic measurement across cell/shrink-to-fit passes. Caption margin/border/
padding boxes align with the table border-box width. Normal-flow placement and
DOM anchors keep the wrapper extent, while table background, border, outline and
shadow painting use the grid extent alone, excluding top and bottom captions.
The host reports physical pixels per CSS pixel through `Platform::device_scale`
(default 1 for existing hosts). Border/outline width computation uses that scale;
box decoration painting aligns edges consistently while retaining fractional
layout, background phase and shadow offsets. Android passes the actual view
density. This is not a font-size override or cross-platform pixel equivalence.
This is partial CSS/SVG coverage,
not a claim of browser equivalence or complete commercial e-reader parity.
The old paginator below remains a diagnostic API, not the current preview path.
See the third-party notice for known fidelity gaps.

The horizontal ruby path keeps explicit/implicit bases and annotations in native
layout boxes, with author styles and source DOM intact. Basic center/start and
over/under placement, base baselines and adjacent-unit wrapping are supported.
It is still partial CSS Ruby coverage, not a complete Japanese typography engine.
The host's optional `Platform::text_em` reports normalized em extents of actual
shaped fallback fonts. `fonts::typo_ascent_ratio` reads bounded SFNT/TTC OS/2 data
without platform dependencies. Ruby positioning consumes these metrics while
the containing inline line resolves overflow/available clearance; font line
boxes and annotation ink placement are not interchangeable.
Unicode line breaking sees ruby base text instead of treating the complete ruby
as U+FFFC, while annotations remain excluded and each rendered base/annotation
pair stays atomic. This preserves Latin words and CJK kinsoku boundaries across
styled text/ruby edges. If such a group meets a float, its complete width is
reserved before choosing the float-side line; standalone CJK ruby units remain
single-pass. A horizontal multi-segment ruby container is represented by an
anonymous inline wrapper of atomic base/annotation fragments, so a line may
break between associated pairs without separating either pair. Multi-level
annotations, spanning bases, inter-character ruby, vertical/bidi layout,
distributed alignment and browser-equivalent overhang remain incomplete.
Formatting whitespace at two adjacent ruby element edges is retained as one
ordinary parent-flow space, so it can wrap and trim like surrounding text. The
base row accounts for that boundary space when aligning its final segment;
arbitrary intra-ruby whitespace pairing is not yet a complete CSS Ruby model.

- `include/book/core`: stable public model and service contracts.
- `src`: implementation of document/layout services.
- `adapters/` (future): EPUB, PDF, CBZ, and other format readers.
- `render/` (future): platform-neutral drawing commands and optional shared raster backends; Skia is not a mandatory migration.
- `platform/` (future): Android, iOS, and HarmonyOS resource/file bridges.
- `tests`: platform-independent contract tests.

The core must not depend on Android, Compose, UIKit, SwiftUI, ArkUI, WebView, or a platform file class. Format adapters provide document data through core interfaces; renderers consume layout output and drawing commands.

## Prototype build

The smoke executable is optional because the Android repository may not have a host C++ compiler configured:

```text
cmake -S book-core -B build/book-core -DBOOKCORE_BUILD_TESTS=ON
cmake --build build/book-core
ctest --test-dir build/book-core --output-on-failure
```

Standalone semantic tests keep assertions enabled even when the library is
optimized. The optional `book_core_text_state_test <font-fixture-directory>
[--benchmark]` verifies shared-face reuse against independently loaded faces:
repeated/fractional/changed sizes, Latin ligatures, CJK horizontal/vertical runs,
Arabic, color-emoji bitmap strikes, OpenType feature changes, outline queries
and invalid input. It requires Roboto-Regular.ttf, NotoSansCJK-Regular.ttc,
NotoNaskhArabic-Regular.ttf and NotoColorEmoji.ttf. A RobotoFlex-Regular.ttf
fixture (or NotoSansDevanagari-VF.ttf) adds variable-axis coverage; absence is explicitly reported, not counted
as a pass. Set `BOOKCORE_TEST_FONT_DIR` to register this executable with CTest;
fixtures are not bundled into production. Diagnostic timing has no test threshold.

The legacy `BookDocument` prototype paginator uses deterministic approximate
metrics only to validate that older data contract. The production HTML path is
different: one continuous CSS layout supplies authoritative HarfBuzz/FreeType
glyphs plus rule-bearing line/block/table-row boundaries. Its portable page-map
and live-origin page-step functions select from those existing boundaries; they
do not measure or lay out the chapter a second time.

`html_interaction` also owns portable text-quote selectors. A selector combines
a fast decoded-DOM UTF-8 hint with bounded context at both endpoints and an
optional exact quote. Its resolver survives text-node repartitioning and minor
content edits without depending on page numbers, glyph coordinates or a final
raster backend. A bounded versioned binary codec is provided for native-shell
databases and synchronization; Android only marshals text nodes through JNI.
Reading positions and annotations both use this codec. Annotation identity,
style, notes, tombstones and synchronization remain native-shell data; BookCore
only owns portable anchoring and range geometry. Android resolves a chapter's
stored selectors in one native batch and caches their paint rectangles rather
than scanning text or rebuilding geometry during every frame.

### Restoring annotations after edits

Reuse one `SceneTextIndex` per immutable chapter. Its first search, capture or
resolution builds a UTF-8 stream and node offsets shared by subsequent queries.
Geometry-only use does not allocate this copy. The standalone
`resolve_text_quote` function constructs the stream for each call.

The BQA1 format and `Hint`, `Exact`, `Context` match values are unchanged.
A valid DOM address must agree with the saved quote and endpoint contexts.
For a moved quote, matching context outside the selected text counts once,
even where the two endpoint windows overlap. A tie or contradictory evidence
returns `TextQuoteStatus::Ambiguous` from `resolve_selector_detailed` or
`resolve_text_quote_detailed`. A missing target returns `NotFound`. Both
produce `std::nullopt` through the original optional APIs. Preserve the saved
selector and note in either case. Offer manual reattachment before replacing it.

Keep the book and spine identity alongside the selector. BQA1 cannot detect a
different passage that occupies the same DOM address and duplicates all saved
text and context. A bookmark or oversized range needs nonempty context for
recovery. Use the default capture limits unless the host has stronger evidence.

To measure restoration of 512 annotations in a synthetic 2,048-paragraph
chapter before and after inserting a paragraph with the same short quote,
configure a Release build with `READER_CORE_BUILD_TESTS=ON` and run

```sh
cmake --build build --target book_core_text_quote_benchmark
./build/book-core/book_core_text_quote_benchmark
```

The benchmark times the resolution loop including first-use indexing. It checks
each returned range and exits with an error on wrong or unresolved results.
Timing is machine-dependent and excluded from CTest.

## Current core foundation

`DocumentTree` is the richer source-side model for new adapters. It preserves
inline nodes (including links, ruby, and footnote references), resource IDs,
source spans, and nested block nodes. The original `BookDocument`/`Block` model
is still supported by `flatten_document_tree()` so the prototype paginator and
existing Android bridge can migrate incrementally without discarding the richer
source information.

The acceptance corpus and its findings are recorded in
`docs/epub-corpus-findings.md`. BookCore models logical RTL page progression
separately from vertical writing mode, and keeps missing-glyph images and
footnote references as first-class source nodes.

`LayoutSession` owns a document and its latest immutable `LayoutSnapshot`.
Repeated requests with the same layout configuration reuse the snapshot, while
document replacement or a configuration change invalidates the cached geometry.
The current cache is whole-document; the public boundary is intentionally ready
for chapter/range caches and opaque platform handles in later phases.

`LayoutConfig::max_pages` and `LayoutSession::reflow_prefix()` now provide the
first incremental contract: a format adapter can request only the first N
complete pages of one spine item, publish them, and later request the complete
item with the same typography configuration. The limit is deliberately local
to one section; it is not a claim that an entire EPUB should be flattened into
one global page list.

## First interaction/layout contracts

The prototype now exposes three platform-independent contracts:

- `LayoutSnapshot`: an immutable pagination result plus page and fragment geometry. Continuous scrolling, snap paging, and curl animation must all consume the same snapshot.
- `InteractionPolicy`: edge tap zones, horizontal page turns, vertical scrolling, long-press selection, and center control toggling are resolved by `resolve_interaction`.
- `SelectionOverlayState`: a `DocumentRange` is projected into selection rectangles, start/end handles, and a safe-area-clamped toolbar rectangle by `make_selection_overlay`.

These APIs intentionally contain no Android, Compose, UIKit, SwiftUI, ArkUI, WebView, or Skia types. Native frontends should translate platform touch events into `InteractionEvent`, render the returned geometry, and keep the document range as the source of truth.

The contract smoke test is cross-compiled for Android x86_64 and executed on the emulator as part of the initial implementation validation.

Float pagination keeps two facts separate. `Avoid` is a certified line/block
edge which may be relaxed when a content-bearing float is taller than the live
viewport. `Prohibit` is an observed adjacent-flow edge that slices at least one
covering float internally; it delimits the protected band but is never a legal
page target. Overlapping and nested floats require every covering float to
certify the same y. This preserves a fitting atomic float as one unit while an
oversized atomic float advances through an explicit geometric fallback instead
of relabelling a convenient wrapped-text edge as safe.

The same live-origin paginator recognizes the direct gap between consecutive
legal edges as an atomic layout region. If the whole region fits a fresh
viewport, a page action stops at its leading edge instead of slicing a block
image, SVG, video or other unbreakable box. A region taller than the viewport is
not trapped: it advances by the viewport extent with `forced=true`. The indexed
continuous page-step path uses the same real viewport extent as the explicit
page map while continuing to suppress duplicated table bands.

Backward live-origin stepping applies the same keep-together decision. If the
nominal previous-window origin falls inside a fitting direct gap or an explicit
`Avoid`/`Prohibit` run, it lands on the region's legal leading edge. It performs
this adjustment only after no normally filled `Allow` edge exists, so ordinary
text line grids still choose the nearest useful line and oversized atomic
content still moves by exactly one viewport.

Links carry the same explicit horizontal-scroll-region ID as text and paint
commands. After region registration, the core follows each retained link
renderer through its actual parent chain to the nearest owner, in O(links x DOM
depth), and stores the result in scene-cache wire 20. Platform adapters do not
infer it from overlapping rectangles. This keeps link hit testing aligned with
selection and annotations after a wide table moves, including cache replay and
nested viewports.

## Surgical EPUB package metadata editing

The portable EPUB adapter now exposes `rewrite_package_metadata`. It accepts the
original OPF bytes plus optional title, creator, publisher and description
families. A missing family is copied byte-for-byte; an engaged family updates
existing element contents, removes surplus elements or inserts the minimum new
Dublin Core elements. Existing element tags and attributes are retained where
possible, while manifest, spine, guide, custom metadata, namespaces and every
unselected source range are copied verbatim.

The XML parser records bounded source spans for this purpose without turning the
normal publication-open path into a mutable DOM. XML text is escaped by the core;
invalid controls, malformed sources, overlapping edits, individual values over
16 KiB and aggregate output over the 4 MiB package budget are rejected. Native
tests cover exact no-op output, self-closing elements, entity escaping, multiple
values, structural preservation, round-trip package parsing and aggregate-budget
failure. ZIP archive rewriting remains outside this API: applications edit the
already extracted workspace so remote synchronization can upload only the OPF.

The guide's `150px × 75px; border-radius:75px 75px 0 0` semicircle exposed an upstream per-corner half-box clamp. Radius normalization now applies one scale factor only when adjacent corners exceed their shared edge. Zero-axis corners become square before calculating that budget. Background, border and overflow clipping share the corrected radii. Scene cache26 invalidates earlier contours; host regressions cover the semicircle, overlapping radii, zero-axis corners and cache replay. Both Android and iOS copies are synchronized.

## Remapped CJK spacing glyphs

Some EPUB fonts map full-size Han glyphs to Unicode combining marks or RTL
letters. The text engine recognizes this only for Unicode SFNT fonts with
reliable canonical glyph names, no GSUB/GPOS/GDEF tables, at least 16 proven
Han substitutions and four false marks. Glyph metrics must also demonstrate
full-size spacing outlines. Sparse aliases and normal OpenType fonts retain
the standard Unicode behavior.

For detected faces, shaping and bidi analysis use the named glyph semantics;
glyph lookup, original UTF-8 text and byte anchors stay unchanged. Spacing
punctuation aliases are included only after the Han evidence threshold passes.
iOS consumes the same classification and uses Core Text glyph-info attributes
on an analysis-only string with identical UTF-16 length. This preserves native
font handling without modifying the publication. Scene cache 27 (Android
publication cache 81) invalidates earlier overlapped layouts.

`substituted_font_test` uses small CC0 synthetic fixtures generated by
`tests/make_substituted_font_fixtures.py` (requires fontTools). It covers normal
marks, sparse aliases, OpenType exclusion, mixed font scope, RTL remapping,
spacing punctuation and original source anchors. No commercial book or font
is included in the fixtures.

## Bitmap strike scale and platform font selection

The bundled hb-ft build enables `HAVE_FT_GET_TRANSFORM`; bitmap-only faces
restore the requested logical scale after `hb_ft_font_changed` selects a strike.
A CC0 generated 32px OpenType CBDT/CBLC fixture verifies 20/30/32/20 sizing and a metrics
round trip. Scalable and variable fonts retain their FreeType-derived scale.
Scene cache 28 invalidates glyph positions measured at a bitmap strike's size.

`font_for_cluster` exposes the same whole-grapheme/variation-selector/last-resort
font choice as shared fallback shaping, without shaping the text. Platforms can
apply their own text/emoji preference and pass authoritative `FontSelectionRun`
values to the itemizer while retaining common shaping and original byte anchors.

### Horizontal overflow and fixed-position paint

Overflow now expands into independent `overflow-x` / `overflow-y` longhands,
including two-value shorthand, cascade keywords, custom properties and
`!important`. Ordinary scroll containers emit the same scene-local parent/child
horizontal regions as tables. Their full horizontal source ink is retained;
viewport clips remain in the parent coordinate space, while text source geometry
keeps offscreen clusters for later reveal, copy and portable selection.
`position:fixed` marks the complete paint subtree (including paths, shadows,
clips and opacity markers) as viewport-relative, preserving display-list order.
Scene cache version 29 invalidates earlier geometry and paint flags. Shared scene
regressions cover hidden/visible overflow, cascade order, nested ownership,
offscreen text lookup, fixed subtrees and cache round trips. Platform presenters
must retain the coordinate owner of clips rather than moving parent clips with
child ink.
