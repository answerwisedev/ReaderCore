# Math in a reflowable chapter

[Two Lights on the Plate](field.md) is a short EPUB about a star measurement.
Follow one equation through a change of type size, a page turn and a switch
to two columns. [The inline comparison](browser.md) shows whether the same
relationships hold in ReaderCore, Chromium and WebKit. Each engine chooses
its own line positions and rasterization.

## Try it

From the repository root, use the [reference renderer](../../examples/render/README.md)
with its default text and HTML features. The following checks use only Python
3.9+ and local fixtures after the build.

```sh
cmake -S . -B build-reference -DCMAKE_BUILD_TYPE=Release -DREADER_CORE_BUILD_EXAMPLES=ON
cmake --build build-reference --target reader-render --parallel 4
exe=build-reference/examples/reader-render
python3 conformance/math/check.py "$exe" --out build-reference/layout/math/field
python3 conformance/math/limits.py "$exe" --out build-reference/layout/math/limits
```

Open `build-reference/layout/math/field/index.html` offline. Select an equation,
then change the layout. The EPUB itself is in the same directory. To render
a page directly and inspect its source ranges, use

```sh
"$exe" build-reference/layout/math/field/two-lights.epub \
  --paragraph optimized --width 390 --height 640 --page 1 \
  --resume --cache-replay --output page.png --json page.json
```

Both paragraph strategies support formulas.

## What layout handles

| Content | Behavior |
| --- | --- |
| `math`, `mrow`, `semantics` | Inline baseline or centered display, including display math inside a paragraph. The first visible presentation branch of `semantics` becomes a row. Annotations stay out of the reading text. |
| `mi`, `mn`, `mo`, `mtext` | Plain-text tokens, glyph fallback, whitespace normalization, mathematical italic for eligible single Latin identifiers, spacing for common operators and stretching for selected fences. |
| `msup`, `msub`, `msubsup`, `mfrac` | Script levels, italic correction, joint script clearance, numerator and denominator positions and a fraction rule. |
| `msqrt`, `mroot` | Radical over a row or indexed root, with a degree placed clear of the sign. |
| `munder`, `mover`, `munderover` | Limits above and below, stretched arrows, braces and bars, and big operators that move their limits beside them in running text. |
| `mmultiscripts` | Scripts before and after a base, with absent ones left out. |
| `mfenced`, `menclose` | Generated fences and separators, also around nothing; boxes, strikes and radicals. This ink has no source text. |
| `mtable`, `mtr`, `mtd` | Matrices with aligned, empty and spanning cells, shared row baselines, spacing, lines, a frame and enclosing fences. |
| `mstyle`, `mpadded`, `merror`, `maction`, `ms`, `mspace`, `mphantom` | Rows, text or space. Unknown attributes are ignored. |

A formula without any text, such as a single empty `mfenced`, is shown as
plain content, because positions in a book are positions in its text.

An expression is an indivisible item. A short last line, float or page
remainder can move it to another line, column or page. Only a formula too
wide or too tall for a fresh column is remeasured at reduced type sizes.
Each trial uses the text engine's 26.6 size grid and reruns glyph selection.
`scale` describes an adjustment already included in the reported geometry.

The primary face supplies [OpenType MATH](https://learn.microsoft.com/en-us/typography/opentype/spec/math)
constants when available. The [font API](../../book-core/include/book/core/text_engine.h)
also exposes variants, assemblies, advances and italic corrections. The
[layout code](../../book-core/src/html_page_math.cpp) uses a subset of those
values and fallback metrics informed by [MathML Core](https://www.w3.org/TR/mathml-core/).
Use a math face such as the [test font](fonts/README.md) for the intended
design. Without a MATH table, spacing depends on the face's x-height and
line metrics. If the face lacks a tall construction, the renderer uses
a larger outline with horizontal scaling about the text origin
(`TextAxis::MathStretch`, `text_scale_x`). A generated radical with no
glyph in the cascade uses a filled outline. A missing author character
remains a missing glyph and keeps its original source range.

## Navigation and paint

For each `Scene::math` entry, [MathNavigator](../../book-core/include/book/core/html_math.h)
provides a snapshot in presentation-tree order. Its constructor takes a
zero-based expression index. The visit numbers returned by `hit_test` and
`locate` are one-based. Parent, child and sibling numbers use zero for an
absent relation. Matrix row and cell coordinates start at one.

```cpp
using namespace bookcore::html;
MathNavigator nav(scene, expression_index);
if (auto number = nav.hit_test(x, y)) {
    const auto& visit = nav.visits()[*number - 1];
    auto label = math_operand_name(visit.operand);
    auto range = visit.source;
    // Localize the operand name and highlight the original text range.
}
```

A tap on a fraction rule addresses the fraction. An ordinary link around a
formula covers the entire formula box. The scene stores half-open command
ranges and UTF-8 source positions in decoded DOM text. Generated ink such
as the root sign and rules contributes no selectable bytes. To announce a
fraction, use the author's `alt_text` or walk the numerator and denominator.
A literal text selection concatenates their source text. Save source anchors
or text quotes across reflow. Rebuild the navigator from the new scene.

The CLI's `math[]` includes tree nodes, operand roles, ranges, positions,
rule boxes and fallback path boxes. Text entries refer to their commands.
Scene windows retain whole formulas. Scene cache v36 validates the tree,
command partitions and source ordering. Rebuild earlier caches and
checkpoints from the book.

## Checks and boundaries

* [The publication check](check.py) runs both paragraph strategies, compares
  fresh and resumed layouts, verifies quotes and anchors, and samples the
  rendered ink. [The browser check](compare.cjs) tests baselines, rules,
  operand order and visible ink within each engine's own boxes.
* [The size check](limits.py) compares seven layouts with a wider control
  using the same requested type size. It verifies the saved nested formula
  after reflow. [The tall fixture](stretch.xhtml) exercises nested fractions,
  a cube root and a six-row matrix in two fonts at two page heights.
  [The radical fixture](radicals.xhtml) verifies the generated outlines
  with a face missing the square root glyph. The output directory
  contains page PNGs and the measurements in `report.json`.
* [Native tests](../../book-core/tests/html_page_math_test.cpp) cover both
  breaking strategies, hit testing, projected scenes, ordinary links,
  invisible operators, whitespace and missing glyphs.
  [Input tests](../../book-core/tests/html_page_math_dom_test.cpp) and
  [font tests](../../book-core/tests/math_metrics_test.cpp) check parsing
  limits and the pinned font's MATH data.

This subset is for horizontal body text. It excludes RTL math, vertical
formulas, formula line breaking, formulas inside ruby, table cells, captions
or footnotes, spanning matrix cells, general operator attributes and
arbitrary MathML styling. Unsupported structures fall back to plain content.
Each formula is limited to 64 levels, 4,096 nodes and 256 KiB of text,
with at most 16 KiB per token. Each matrix is limited to 64 rows, 64 columns
and 1,024 cells. Hosts provide fonts, localized speech, accessibility
controls and any publication fallback policy.
