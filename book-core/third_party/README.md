# Pinned continuous HTML backend

litehtml v0.10, commit 9bc84b8b8d15a4e50f18b327aa30955048b441c2:
https://github.com/litehtml/litehtml/tree/9bc84b8b8d15a4e50f18b327aa30955048b441c2

Downloaded source archive SHA-256:
ff09151e75079bad74cb4f1dc5411e4cbc39452a9e86834df7c56289833dc53f

The archive above is the upstream baseline. BookCore only uses it to parse
HTML and CSS and to resolve the cascade. Its box layout, painting and font
code have been removed, so entries below about render items, line boxes and
painters describe earlier local versions. Local integration patches are:

- `element::language` and `document_container::text_language` keep their
  fallback strings in the implementation files. Mixed C++17/C++20 builds on
  Apple platforms could merge a dynamically initialized local static with
  read-only storage from a C++20 translation unit during optimized linking.

- `string_id.h` fixes the enum's underlying type to `int` so
  dynamically interned HTML and CSS names can exceed the built-in ID range.

- The `document_container::flow_columns` opt-in enables logical column
  declarations in `style.cpp` and `style.h`. The cascade expands `columns` and
  the column component of `gap` per longhand, including deferred `var()` values.
  It retains `column-fill` and the column-specific break values in `types.h`.
  `css_properties.h` exposes the gap unit for percentage resolution against
  the final inline extent.

- `render_table`, `render_item`, `render_block_context` and `render_inline_context`
  expose optional first in-flow line/table-row baselines. Baseline-aligned cells
  share a row baseline; displaced below-baseline content contributes to minimum
  row/span heights. Empty cells synthesize the bottom content edge. Spans count
  actual internal spacing/collapsed overlaps, and nested tables export their
  first row including caption offsets. Content alignment is delta-based and
  reset per pass; backgrounds/borders and normal source anchors remain distinct.

- `render_table` paints section backgrounds beneath rows and cells. The
  positioning area covers the row group, including the top caption offset.
  Separated cells clip the paint to their own boxes so that border spacing
  stays transparent. Replayed table headers use the same display commands.

- `render_table` includes caption min-content in column/grid width constraints
  and memoizes its isolated intrinsic pass for the immutable render tree. Caption
  boxes align against the full table border box, outside its vertical insets.
  `render_item::get_draw_content_box` separates table grid paint from the full
  normal-flow wrapper extent. Background/border/shadow and outline painters use
  that box; top/bottom caption extents reset on each layout pass. DOM/source
  anchors and flow geometry are not rewritten for painting.

- `master_css.h` omits unconditional table font-size/weight/style resets that
  belong only to HTML quirks mode. EPUB/standards tables and captions use normal
  CSS inheritance, including nested tables; author overrides and the `th` bold
  rule remain. HTML captions have their standard default text-align:center;
  generic CSS table-caption boxes do not receive that tag-specific rule.
  BookCore does not emulate legacy document modes in this profile.

- `css_properties.cpp` implements the HTML header's conditional UA alignment:
  absent a cascaded header declaration, inherited initial `start` becomes center.
  Non-initial parent alignment, explicit author CSS and legacy alignment hints
  remain intact. `style.cpp` retains explicit `text-align:unset` as inheritance
  and `initial` as `start`; neither is confused with an absent declaration.
  This does not implement every CSS-wide keyword for every property.

- `css_properties`, `text_decoration.h`, `line_box`, `render_item`, `el_text` and
  the optional `set_text_decorations` container callback retain decorating-box
  origins independently of leaf fonts. Non-inherited decoration longhands and
  additive ancestor lines are distinct; atomic/out-of-flow/rt/rtc boundaries
  stop propagation. Line-relative baselines, uniform over/underline metrics,
  descendant-size strike metrics and transient origin identities reach the
  shared painter. Skip-ink still queries the actual leaf glyphs. The 64-origin
  limit diagnoses excess effects without dropping text. Relative inline offsets
  apply once per flow, not at every endpoint/continuation, and reset on intrinsic
  re-layout. Hosts needing source-aware decoration must implement the optional
  callback; merely relying on inherited font underline flags is insufficient.
  Optional `text_font` aliases share text shaping independently of decoration/
  emphasis paint handles; el_text still uses the original handle for emphasis.

- `text_decoration_span`, `render_inline`, `line_box` and `html_tag` retain
  non-text horizontal endpoint intervals for ancestor decorations across
  descendant inline margins/borders/padding. The optional `draw_decoration_span`
  callback paints them in the affected box's own effects/opacity context, without
  glyphs or DOM sources. Own-origin edges and wrapped continuations are skipped.
  `render_inline_context` gives empty in-flow geometry (including hidden/empty
  children) an analysis-only bidi token and tracks shaping segments through
  geometry boundaries, including empty siblings. Segment lookup is linear.

- `render_item.cpp` passes the padding box (not the content box), border box and
  outer radii to the optional `document_container::set_overflow_clip` callback.
  BookCore normalizes the outer contour before subtracting borders, reusing its
  shared background clip geometry. The default callback preserves compatibility
  with containers implementing only `set_clip`; no host-specific radius logic
  is introduced into litehtml.

- `render_ruby.h/.cpp`, the display/style registry and inline render dispatch add
  horizontal ruby formatting. Anonymous base/annotation rows preserve the source
  DOM, inherited author styles and base baselines; center/start and over/under
  placement are implemented. Annotation used line-height is separate from author
  computed styles. `el_text.cpp` keeps fractional painting coordinates, needed for
  annotation centering as well as normal inline text. The container's optional
  layout-warning hook reports selected partial cases. Multi-level/spanning ruby,
  within-container line breaking, distributed alignment, overhang and vertical/
  bidi behavior are not complete; see the Android README and benchmark evidence.
  The `text_em` callback supplies actual-run typographic metrics; ruby exposes
  annotation overflow separately from its base box. `line_box` and the inline
  context resolve top padding / previous-line clearance, without injecting CSS.

- `document_container.h`: optional font-face descriptor callback.
- `css_tokenizer.h/.cpp`: retain whether a token was separated by a comment.
  BookCore's context-sensitive unicode-range parser preserves that lexical
  barrier rather than joining `U/**/+69` into a valid range. Other token repr,
  CSS values and author source bytes are unchanged.
- `stylesheet.h/.cpp` and `html_tag.h/.cpp` index sorted selectors by a
  required ID, class or tag in the rightmost compound. General candidates
  and indexed hits merge in cascade order before full matching. Small and
  dense sheets use the linear path. Each document owns its index.
- `stylesheet.cpp`: dispatch active `@font-face` rules (including imports/media)
  before computed fonts. BookCore constructs a fresh document for each layout;
  live media-query updates of registered faces are not supported by this hook.
- `style.cpp`: preserve quoted family names instead of losing embedded commas.
- `css_properties.cpp`: retain fractional computed font sizes in font descriptors
  instead of rounding before host measurement. Distinct subpixel sizes retain
  distinct cache entries, positive sizes do not become the zero-font sentinel,
  and em boxes/tracking use the same size as Android Paint.
- `string_id.h`, `style.cpp`, `css_properties.h/.cpp`, `font_description.h`:
  parse and inherit author letter-spacing/word-spacing lengths, normal/initial/
  unset resets and negative values. Resolve font-relative lengths before
  inheritance; include computed spacing in font cache keys. BookCore applies
  word separators to measured advances and positioned draw commands. Letter
  tracking is applied between visible grapheme clusters by the shared
  TextItemizer/HarfBuzz path after bidi and fallback, with optional ligatures
  disabled and line-end spacing removed by the layout container.
- `css_properties.cpp`, `font_description.h`, `types.h`: tell `font-variant:
  small-caps` apart from a bare `smcp` feature in the font key, and carry the
  handle of the reduced font that stands in for missing small capitals.
- `el_before_after.h/.cpp`, `document.cpp`, `html_tag.h/.cpp`, `element.h/.cpp`,
  `style.cpp`, `document_container.h`: fill `::before`/`::after` in one pass in
  document order once the cascade is complete, instead of while rules are
  applied. This pass holds the counters (reset before increment, scopes, list
  styles formatted by the host), `quotes` and its nesting. `content` keeps its
  tokens, and declarations that cannot be generated are dropped. Generated boxes
  are no elements to structural selectors.
- `css_length.h/.cpp`, `document.cpp`, `css_properties.cpp`: `calc()`, `min()`,
  `max()` and `clamp()` for lengths, percentages and numbers. Font and page
  units are resolved with the element; a mixture with percentages stays a
  formula with `units()` a percentage, and `calc_percent()` evaluates it.
- `html_tag.h/.cpp`, `el_table.cpp`, `el_td.cpp`, `el_tr.cpp`, `el_div.cpp`,
  `el_para.cpp`, `master_css.h`: more presentational attributes of HTML, and the
  lengths and page breaks of MOBI.
- `css_selector.cpp`, `html_tag.cpp`: `:where()`. `style.cpp`: keywords of
  `object-fit`, `text-align-last` and `text-wrap` for the layout, and
  `font-variant-caps` with `all-small-caps`.
- `stylesheet.cpp`: evaluate `@supports` and read its rules, and those of
  `@layer`, in place.
- `master_css.h`: quotation marks of `q`, branches of `epub:switch`, `bdo[dir]`,
  and the HTML defaults of `small`, `big`, `dfn`, `var`, `address`, `dialog`,
  `details`, `summary`, `fieldset` and `legend`.
- `style.cpp`, `css_properties.h/.cpp`: `font-variant-numeric` as font features.
- `style.cpp`: canonicalize the EPUB 3 `-epub-text-emphasis-*` properties and
  the `-epub-`/`-webkit-word-break` compatibility spellings to their existing
  unprefixed cascade slots. Vertical-only EPUB properties remain diagnosed
  until the native vertical layout stage exists.
- `document_container.h`: optional whole-inline-context Unicode boundary hook.
- `document.cpp` takes ownership of Gumbo output before invoking the HTML
  parse milestone so a throwing host callback releases the tree.
- `el_text.h/.cpp`, `document.cpp`: text styles retain transformed text and font
  metrics without eagerly resolving widths. Formatting contexts request exact
  widths on first use; seeded contextual cluster advances replace pending
  isolated measurement. Adjacent punctuation boundaries are retained logically
  and applied once, in the original opening-then-closing order, before cross-DOM
  context correction. Conditional hyphen measurement resolves the base width
  before saving/restoring it. This changes work scheduling, not author geometry,
  and is not arbitrary-window resumable layout or complete lazy DOM preparation.
- `render_block.h/.cpp`, `render_item.h`, `render_block_context.cpp`: expose
  request-local pending geometry while ordinary nested block calls are active.
  A completed nested child can advance the first-viewport frontier without
  waiting for a chapter-wide wrapper. Pending origins reproduce first-child
  margin collapse and parent auto-margin placement; fixed/intrinsic/reflowing
  extents, decorated/overflow boxes, positioned/float/column and table/flex
  ancestor paths wait for a completed outer block instead. BookCore restores
  all temporary positions and future-sibling skip flags even on cancellation;
  the same original render call then finishes the authoritative full scene.
  This is early prefix publication, not a paused/resumable layout engine.
- `css_shadow.h`, `string_id.h`, `style.h/.cpp`, `css_properties.h/.cpp`:
  parse author text-shadow lists and compute inherited absolute lengths while
  retaining currentColor until use. Invalid lists do not replace prior valid
  declarations. `el_text.cpp`, `html_tag.cpp`, `document_container.h` pass shadows
  for text and textual list markers through an optional container hook.
  `render_item.cpp` marks inline painting boundaries so BookCore can keep
  neighboring foreground above shadows without crossing stacking contexts.
- The same shadow parser also accepts original box-shadow lists (spread/inset),
  with non-inherited default/unset semantics and computed lengths. html_tag.cpp
  dispatches outer shadows before backgrounds and inset shadows before borders,
  omitting internal collapsed-table outer effects. Geometry/blur paths are in
  BookCore, not platform-specific code in litehtml.
  Core commands, host drawing contracts, budgets and limitations are documented in
  `book-core/README.md`; none of this changes author files or line layout.
- `html_tag.cpp` joins horizontal LTR inline fragments for default decoration
  slicing, including shared background origin/size, radius and shadow geometry;
  table-row cell boxes are kept out of this inline path. `line_box.cpp` excludes
  endpoint margins from decoration border boxes. `background.h` carries an
  optional paint window independent of CSS background-clip, so host tile
  enumeration remains bounded by visible fragments rather than the whole strip
  per line. No native platform types are introduced. Clone, bidi/vertical and
  block-in-inline splitting remain incomplete. Percentage-radius behavior follows
  the joined-box reading of CSS Break 3 and differs from the tested Chromium
  version's per-fragment percentages; see the recorded reference test.
- `style.cpp`, `css_properties.h/.cpp`, `line_box.cpp`: parse signed vertical-align
  lengths/percentages, compute percentages against the element's own line-height,
  preserve computed values for explicit inheritance, and apply offsets to inline
  subtrees and replaced elements. Translate top/bottom-aligned subtrees without
  discarding their descendants' first-pass baseline offsets. Existing keyword
  and table-cell behavior remains. `line_box.h/.cpp` also combines parent strut
  and each inline's half-leading extents (including negative leading), retains
  independent top/bottom subtree heights and aligns inline `middle` using the
  child's ascent/descent. Inline image baseline synthesis includes margins;
  clipped inline-blocks use the bottom margin edge, without changing flex
  baseline synthesis. Empty/break-only struts retain their leading in exported
  baselines. Synthetic Android browser-reference tests cover focused geometry,
  not complete CSS inline conformance or cross-platform font equivalence.
- `render_inline_context.cpp/.h`, `line_box.cpp/.h`: preserve no-break groups
  across style tags, move trailing groups together, and retain author nowrap/pre
  policy. Conditional soft-line-end trimming is reserved only when subsequent
  content exists before the next forced boundary; final punctuation must not
  borrow space that `finish()` deliberately leaves untrimmed at a paragraph end
  or hard break. Trailing collapsed whitespace/empty ordinary inline markers do
  not create that continuation. These are local integration changes, not
  upstream litehtml behavior.
- `style.cpp/.h`, `css_properties.cpp`, `master_css.h`: flow-relative box
  properties and sizes (`margin-inline-start`, `inset-block`, `block-size`,
  including the old WebKit names) keep their place among the declarations and
  receive physical names once direction and writing mode are computed. The
  default sheet uses them for block margins and list indents.
- `document_container.h`: `page_writing_mode()` supplies a writing mode the
  reader chose instead of the book's own.
- `document.cpp`, `document_container.h`: optional raw inline-SVG subtree hook;
  BookCore creates a replaced element without flattening its children into HTML.
- `render_item.cpp`, `render_image.cpp`: unresolved normal-flow percentage height
  behaves as auto, preserving replaced-element aspect ratio instead of using a
  propagated viewport height or producing zero height.
- `render_fraction.h`, `master_css.h` implement a compact inline MathML
  fraction with two measured, source-backed rows. The enclosing line aligns
  the rule to the font's x-height axis and wraps the entire fraction together.
  See the [supported subset](../../conformance/publication/README.md#inline-fractions).
- `render_image.cpp/.h`: apply author min/max dimensions on both axes using the
  CSS 2.2 replaced-element constraint table, including conflicting constraints,
  definite zero, border-box dimensions and unresolved percentage height limits.
  Resolve padding/borders before border-box calculations. Intrinsic images are
  not implicitly scaled to the viewport; that is a separate reader policy.
- `string_id.h`, `style.cpp`, `css_properties.h/.cpp`: original outline shorthand
  and longhands, independent offset, currentColor, inheritance and cascade.
  `render_item.h/.cpp`, `render_table.cpp`, `types.h`: ink-only outline drawing after content,
  respecting ancestor clips without applying the element's own overflow clip.
  Outlines reuse the native border-path painter and do not enter box layout.
  Auto style uses a solid UA outline; this is not keyboard-focus behavior.
  Fragmented inline outlines currently enclose each fragment separately;
  connected unions and exact complex corner expansion remain to be refined.
  `document.h` conservatively records whether author outlines exist, skipping
  the extra traversal for ordinary documents. An unmatched inline overflow
  clip restore in `render_item.cpp` is also guarded by the same condition as save.
- `render_table.cpp`: retain non-percentage author cell heights as row minimums
  after intrinsic content layout, including box-sizing and spanning cells.
  Previously an empty cell with an absolute height collapsed to zero. Content
  taller than the declared height remains the larger minimum. This does not
  implement a new percentage-height/rowspan distribution algorithm.
- `render_table.cpp`: include colspan internal spacing/collapsed overlaps both
  in intrinsic constraints and in shrink-to-fit measurement. Reconstruct final
  cell widths from local column sizes rather than subtracting large coordinates.
  `formatting_context.cpp` preserves local coordinates when no floats exist;
  `line_box.cpp` uses a relative float-arithmetic tolerance (8 float epsilons)
  for width fits. A real 0.01 CSS-pixel deficit still wraps. These changes do not
  by themselves implement a full CSS Tables algorithm.
- `table_borders.cpp`, `table.h`, `render_table.cpp`, `render_item.h/.cpp`:
  resolve collapsed cell/row/row-group/column/column-group/table edge candidates
  before measuring cells. Hidden/none, width, style and origin precedence feed
  half-border layout insets; a table-owned edge grid paints shared borders once.
  Collinear segment overlaps are removed. Equal-paint perpendicular junctions
  intentionally composite like the tested browser, including translucent colors.
  Non-solid styles reuse the border painter under segment clips. Explicit cell
  widths are converted from their author box-sizing to border-box column slots.
  The current grid and equal-origin tie breaking are horizontal LTR; this does
  not establish RTL/vertical tables or arbitrary corner interoperability.
  Render insets do not overwrite computed author CSS.
- `el_table.cpp`, `master_css.h`, `element.cpp`: retain original col/colgroup DOM
  and computed styles, give them their normal UA display roles, and omit separate
  render boxes so anonymous cells are not generated for column metadata.
- `types.h`, `string_id.h`, `style.cpp`, `css_properties.h/.cpp`, `table.h/.cpp`
  and `render_table.cpp`: parse non-inherited `table-layout:auto/fixed`, with
  explicit inherit/initial/unset and the existing variable/cascade path. Fixed
  layout with a non-auto width takes constraints from original col/colgroup
  metadata and the first row only; later content does not run intrinsic column
  sizing. Spanning widths divide before explicit columns override their shares.
  Absolute constraints can enlarge a table; percentages use the distributable
  grid and normalize against remaining space, not recursively inflate the table.
  Caption min-content, spacing, box-sizing and collapsed insets remain active.
  A colgroup without col children supplies span widths; a group with children
  does not implicitly inherit width in fixed mode. Auto-width tables still use
  the automatic algorithm, even if computed table-layout remains fixed.
  The design follows CSS2 table constraints and is checked against same-source
  Android WebView geometry; Chromium's table_layout_utils.cc was consulted for
  over-constrained percentage and colgroup behavior, not vendored or copied.
  Later rows may add columns deterministically (CSS2 leaves that case undefined);
  RTL/vertical grids and exhaustive percentage/intrinsic cycles are not claimed.
- `table.cpp`, `render_table.cpp`: record an occupied-until row for every spanned
  column, instead of rescanning prior rows and overlooking secondary colspan
  slots. Row spans are limited to the containing group; zero spans the remaining
  group. Bounded HTML span parsing avoids atoi overflow/negative/zero colspans.
- `table.cpp`: when selected columns have no min-to-max flexibility, distribute
  surplus proportionally to max-content widths (equally if all are zero), not
  exclusively to the last column. This keeps empty and fixed-width grids usable.
- `render_item.cpp`, `master_css.h`: explicit table width excludes margins and
  applies padding/borders once through box-sizing; HTML tables have the normal
  border-box UA default, while author content-box remains supported.
- `types.h`, `render_item.cpp`, `render_block.cpp`, `render_block_context.cpp`:
  distinguish a float-free available width from the percentage containing block.
  Auto independent blocks fill the exclusion band without re-resolving percentage
  padding, margins or width against that narrower band. Fixed-width blocks and
  tables compute auto margins in the resolved band. Minimum widths participate
  in float placement so an overflow BFC cannot cover a preceding float when it
  must move below one. Request-local preview margin calculations use that band;
  no state or format was added to scene wire 10. Same-source attached WebView
  tests cover left/right/opposing floats, clear, min/max widths, nested content,
  percentage insets and centered fixed tables; native tests cover cache and
  window projection. Shapes, vertical writing and paged floats remain incomplete.
- `render_block_context.h/.cpp`: preserve natural block content height and shift
  in-flow children for table-cell middle/bottom alignment after row sizing.
  Repeated alignment uses a delta, and each layout resets the shift; absolute
  and fixed children are not moved. Nested-table, block-margin and rowspan
  reference cases supplement the existing inline-cell alignment path.
- `document_container.h`, `css_properties.cpp`: an optional device-pixel-ratio
  callback makes computed border/outline widths snap in physical pixels, not
  whole CSS pixels. `html_tag.cpp` retains fractional box geometry until the
  BookCore painter aligns shared edges to the host pixel grid. Layout and text
  advances are not rounded by this paint alignment.
- `background.h/.cpp`, `gradient.h/.cpp`: keep one repeating gradient period
  instead of expanding indefinitely, distinguish omitted positions from explicit
  zero, apply ascending stop fixup and distribute unspecified stops by the gap.
  Preserve interpolation descriptors in all three gradient kinds; legacy sRGB
  stops default to sRGB unless explicitly overridden. Explicit circle radius also
  sets its second axis. `css_properties.cpp` resolves gradient currentColor and
  font-relative centers/radii before painting. Portable shader preparation is in
  BookCore's `html_gradient.cpp`, not the vendor or Android CSS parser.

All other vendored files are retained unmodified.
litehtml uses BSD-3-Clause; its bundled gumbo uses Apache-2.0. Notices are
retained here and packaged as Android assets under bookcore-licenses.

This is an isolated BookCore backend, not a public document model. The public
boundary is book/core/html_document.h, with host font/resource callbacks and
native continuous draw commands. No JavaScript execution, network access,
WebView or app CSS injection. The engine's UA defaults are distinct from
author/user CSS and are necessary to define default HTML element behavior.

Known gaps remain: full web-font coverage, full Unicode line breaking/shaping,
advanced ruby (multi-level/spanning/vertical/distributed alignment)/media, full SVG integration, advanced gradient color spaces/degeneracies, advanced border decoration,
selection/hit-testing and source anchors. Runtime warnings are partial coverage,
not a conformance certificate. Visual comparison against reference e-book readers remains required.

## Unicode segmentation dependency

libunibreak 8.0, tag `libunibreak_8_0`, commit
`28a2756b864c343f438cd22537d49d394d4666a5`:
https://github.com/adah1972/libunibreak/tree/28a2756b864c343f438cd22537d49d394d4666a5

Downloaded GitHub API source archive SHA-256:
`6a81c81c797029eb2779adc715042955caf22584d01920e47c0735ec8e83419d`.
The `src/`, LICENCE, README and NEWS are upstream files, unmodified; CMakeLists.txt
is our static-library adapter. Its zlib-style license and the Unicode data
license are packaged in `bookcore-licenses/libunibreak.txt` and `unicode.txt`.
Upstream test files retain their original Unicode copyright notices.

BookCore intersects UAX #14 line opportunities with UAX #29 grapheme
boundaries using Unicode 17.0 data. The vendored source has one BookCore-only
ABI-neutral wrapper, `ub_get_char_lb_class_lang`, which exposes the raw UAX #14
class to the CSS Text tailoring layer. The Unicode tables and algorithms remain
unchanged. Layout resolves `line-break: auto/loose/normal/strict/anywhere`
without Android APIs. Thai dictionary segmentation remains unsupported.

For shaping and hyphenation, layout inherits the nearest
`lang` or `xml:lang` declaration, including on inline elements. On a single
element `lang` takes precedence. A root without either attribute uses the
language supplied by the caller, typically from the EPUB package. Missing
metadata and explicitly empty or rejected tags resolve to `und`. BookCore trims
ASCII whitespace, lowercases ASCII letters and converts underscores to hyphens.

## Hyphenation data

CMake embeds the UTF-8 patterns and exceptions from CTAN `hyph-utf8`
(2026-02-21). Each language's immutable Liang trie is built on first use.
The [data inventory](../data/hyphenation/README.md) lists the upstream
revision, checksums, minimum lengths and individual license notices. Native
packages include the notices in `licenses/book-core/data/hyphenation/<tag>/LICENSE.txt`.

CSS `hyphens: auto` selects patterns by primary language. All English tags use
US English, all German tags use the 1996 spelling reform, and Brazilian and
European Portuguese share a table. French, Spanish and Italian each have one
table. Unknown and unsupported languages have no automatic hyphenation.

Automatic matching skips all-uppercase words, unsupported character combinations,
words over 256 graphemes and words containing an explicit soft hyphen (U+00AD).
The default `hyphens: manual` honors soft hyphens. `hyphens: none` suppresses
both manual and automatic hyphenation. Chosen breaks preserve the original
UTF-8 source ranges for selection and annotation.

## Shared text shaping dependencies

HarfBuzz 14.5.0 is taken from the official release archive. Its published
SHA-256 is `b7132e148358a45185c9feafd049dbaf243649d3c44414b3534d9c95d18592b9`.
BookCore builds the supported `src/harfbuzz-world.cc` unity translation unit
with the FreeType backend and no platform text framework. HarfBuzz uses the Old
MIT license; its notice is packaged as `bookcore-licenses/harfbuzz.txt`.

FreeType 2.14.3 is pinned to tag `VER-2-14-3`, commit
`0a0221a1347e2f1e07c395263540026e9a0aa7c7`. The initial build intentionally
disables optional zlib, bzip2, PNG, Brotli and HarfBuzz discovery. WOFF is instead
normalized by a shared bounded decoder before either FreeType or the platform
painter receives its bytes; WOFF2 is still pending. Its FTL notice
is packaged as `bookcore-licenses/freetype.txt`.

`book/core/text_engine.h` is the public neutral boundary. It copies font bytes,
supports TTC indexes, shapes with y-down coordinates and UTF-8 cluster ranges,
and selects fallback faces only at Unicode 17 extended-grapheme boundaries.
Fixed-size Android color Emoji strikes are scaled through hb-ft. Android Paint
does not enter this service.

## WOFF inflater dependency

zlib 1.3.2, tag `v1.3.2`, commit
`da607da739fa6047df13e66a2af6b8bec7c2a498`:
https://github.com/madler/zlib/tree/da607da739fa6047df13e66a2af6b8bec7c2a498

Pinned codeload archive SHA-256:
`b9258cf6254e7f7c37f1cd61dba943a1c5ea3cff5718c789834dac359094f5f7`.
Only the inflater/checksum/allocation translation units are linked by BookCore;
there are no gzip filesystem APIs, encoder, platform discovery or network fetches
at build time. The static PIC target uses upstream `Z_PREFIX` and hidden symbols
to isolate it from OS/framework zlib implementations. Its license is packaged
as `bookcore-licenses/zlib.txt`. The sole vendor patch is `.gitignore`, retaining
the release's supplied `zconf.h` in source control; actual C sources/headers are
unmodified.

`book/core/font_woff.h` validates input/output limits, header/directory lengths,
table overlap/alignment/padding, decoded-size consistency and optional block
placement before allocation/inflation. It preserves physical table order and
table bytes, reconstructs sorted SFNT directory/search fields, and rejects failed
streams, decoded length mismatch and hidden trailing compressed data. Metadata
payloads are intentionally not inflated or parsed; invalid metadata contents
cannot affect rendering. This container gate is not a complete font-table
sanitizer or untrusted-document security/fuzzing audit.

## WOFF 2.0 dependencies

Google WOFF2 decoder, commit `fb9c3379f2605b10f3e8f1d9636664ab5576775c`:
https://github.com/google/woff2/tree/fb9c3379f2605b10f3e8f1d9636664ab5576775c
Codeload archive SHA-256:
`f32f80941d621632fd668a00f3e30b00cde69df04ccb4730afb1809144bc6299`.
Upstream CMake's version still says 1.0.2; the commit, not that legacy version
string, identifies this pinned snapshot. Full source/license tree is retained.

Brotli v1.2.0, commit `028fb5a23661f123017c060daa546b55cf4bde29`:
https://github.com/google/brotli/tree/028fb5a23661f123017c060daa546b55cf4bde29
Codeload archive SHA-256:
`0afe09a53c8bad9861c8dd1fc1284308d54f19d2979ba3541cfdcc9b05fe360f`.
Full source/license tree retained without local source modifications. Both
dependencies are MIT licensed and their complete notices ship in Android assets.
Only Brotli common/decoder and WOFF2 decoder are linked as hidden static libraries;
upstream host discovery, encoders, tools and network downloads are not enabled.
FreeType's optional Brotli discovery remains disabled: normalize once before
both Android and FT/HB consume the same document-local bytes.

Local WOFF2 patch: `src/woff2_dec.cc` checks signed contour/simple-point bounds
before large scratch allocations; replaces assert-only hmtx outline-size checking
with runtime rejection; uses Brotli streaming to reject hidden compressed trailing
bytes and caps Brotli's tracked scratch allocations at 32 MiB. Its arbitrary
100:1 compression-ratio rejection is removed in favor of BookCore's independently
bounded transform stream and actual output. All other WOFF2 sources are unmodified.
`book/core/font_woff.h`/`src/font_woff2.cpp` enforce structural validity, canonical
Base128, supported transforms, per-face unique tags/glyf-loca pairs, table/face
counts, optional block bounds/alignment/zero padding, a 16 MiB input/transform
stream cap and actual output <= the supplied limit (max 16 MiB). Header reserved
and totalSfntSize are treated per WOFF2, not copied from the WOFF 1.0 rules.
The container gate is not an exhaustive font sanitizer/security/fuzzing audit;
upstream limitations on collections with shared transformed hmtx remain.

## Unicode bidi and script dependency

SheenBidi 3.0.0, tag `v3.0.0`, commit
`cfe430e7375a7845b679adae9d51dac6deaa8858`:
https://github.com/Tehreer/SheenBidi/tree/cfe430e7375a7845b679adae9d51dac6deaa8858

GitHub API tag archive SHA-256:
`187dbf267ac0516df48e75c6de301fef128e98511e5a1cddc857dd02fbd8ea5f`.
Only upstream Headers, Source, build templates, README and LICENSE are vendored;
they are unmodified. Tests and generator tools are omitted from the Android
source package. SheenBidi is Apache-2.0 and uses Unicode 17.0 data.

`book/core/bidi_engine.h` owns UTF-8 paragraph analysis and exposes line-specific
visual runs, embedding levels, mirrored code points and ISO 15924 script tags.
It does not reorder the source or convert anchors to platform UTF-16 indexes.
Line breaking remains a separate earlier stage because UAX #9 L1-L2 must run on
the actual line range.

## SVG dependency

LunaSVG v3.5.0, commit `83c58df8103dc7dca423dfd824992af94d49bed6`:
https://github.com/sammycage/lunasvg/tree/83c58df8103dc7dca423dfd824992af94d49bed6

GitHub API source archive SHA-256:
`eef27349e8bda119f0e91e9b7dcd5027ac8dd3faf64bb22294f41f22157c9fe7`.
The archive contains PlutoVG 1.3.1 (not fetched dynamically at build time).
Both are MIT licensed. PlutoVG also contains FreeType-derived raster/stroker/math
sources under FTL and stb headers under dual MIT/public-domain (MIT selected).
All notices remain in the vendor tree and are packaged in Android license assets.

Local LunaSVG patches are `include/lunasvg.h`, `source/lunasvg.cpp`,
`source/graphics.h`, `source/graphics.cpp`, and `source/svgelement.cpp`:
per-document image and font loader overloads are installed before parsing.
BookCore always supplies the image loader, including during dimension probes, so
the upstream direct-filesystem image fallback is never used by BookCore. Visible
SVG text resolves the document's exact `@font-face` resources (raw SFNT/TTC,
decoded WOFF/WOFF2, or de-obfuscated bytes) and host system faces without enabling
upstream global system-font scanning. Loaded SVG faces and failed lookups are
memoized only for that LunaSVG document. In `source/svggeometryelement.cpp`,
line bounds use the minimum endpoint and absolute extent on each axis.
This keeps reversed lines valid in opacity groups, patterns and fragment
queries while preserving the direction of the path for dashes and markers.
`plutovg/source/plutovg-blend.c` uses bilinear
premultiplied-alpha sampling for transformed plain images, replacing nearest
neighbor; untransformed fast paths and tiled textures are unchanged. The cover
comparison exposed the jagged image text that motivated this patch. The same
file uses the last color at coincident gradient stops to start the following
interval, preserving hard edges in linear and radial gradients.
In `plutovg/source/plutovg-font.c`, create recursive C11 mutexes with the
required plain base type so Android initializes the glyph and font caches.
Other vendored
LunaSVG/PlutoVG files are unmodified.

`book/core/svg.h` exposes host-neutral dimensions, fragment bounds and
premultiplied ARGB rasters. Android resolves/samples raster dependencies within the book directory;
the C++ backend parses and renders paths, transforms, gradients, clips, masks and
viewBox/preserveAspectRatio. No AndroidSVG, browser, script execution or source
file conversion is involved. Document probes do not decode nested images.

This is not full SVG conformance: HTML stylesheet inheritance into inline SVG,
browser-grade complex-script SVG text shaping, filters, foreignObject, animation,
nested external SVG resources, fragment views and SVGZ remain incomplete.
Source/raster/font/reference budgets are not a substitute for a
parser/rasterizer/font fuzzing and security audit.
