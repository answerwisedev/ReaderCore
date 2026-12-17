# Publication behavior

From the repository root, run
`python3 conformance/publication/check.py build-reference/examples/reader-render`.
Each case runs at 360 × 420 and 720 × 640 with publisher styles and at 480 × 540
with the reader stylesheet and a 26 CSS pixel body font. These are inputs. Page
breaks and glyph positions are evaluated against that run's boxes.

| Sample | Failure the test should catch |
|---|---|
| [Justification](paragraph.xhtml) | Missing text, unjustified non-final lines or a page break cutting through a text run. |
| [Daily log](table.xhtml) | Repeated header missing on a continuation page, including white letters on a lost dark background. |
| [Soundings](notes.xhtml) | Missing noteref, cloned note in the same body or repeated full-width note at the end of the next page. |
| [Plate](plate.xhtml) | Lost author break, caption separated from the figure, wrong aspect ratio or an empty SVG. |
| [Fraction](fraction.xhtml) | Flat or detached operands, missing fraction rule, a misplaced highlight or a silent fallback. |
| [Repeated sentence](repeated.xhtml) | The second visible sentence maps to the title or the first sentence after a style, viewport or DOM change. |

The staged comparison uses an unannotated continuous viewport. Page composition
and saved quotes have their own checks. Replay comparisons use one executable
and identical inputs within one run. A different device can make different
line and page decisions.

This suite uses the default rich layout path. The local footnote check
exercises an isolated full-width text band already placed in full on an
earlier page. Decorated, overlapping or partially placed
notes can remain in normal flow. The separate [Flow footnote suite](../footnotes/README.md)
checks page-bottom notes and continuations.

## Inline fractions

In the default rich path (`layoutEngine: litehtml`), a horizontal `math`
element can contain a direct `mfrac` with two operands.
Each operand may be a text token (`mn`, `mi`, `mo`, `mtext`) or a simple
`mrow` of those tokens. The two rows use the normal font and text shaping
pipeline. The default compact size is 71% of the fraction font. Author CSS
can change the size or color. Both operands keep their DOM text nodes and
UTF-8 offsets for selection.

The inline object moves to the next line as a unit. Its width uses the wider
row and the surrounding line accommodates the full stack. The rule inherits
the fraction color. The renderer uses half the font x-height as the axis above
the baseline and a text-decoration stroke estimate. This path uses ordinary
font metrics and leaves the report’s `math` array empty.

The publication check exercises single and unequal-width operands, checks the
rule in the measured gap between rows and reselects individual operands after
cache replay. The native scene test also checks line wrapping, simple rows and
explicit diagnostics for unsupported expressions. Nested fractions, radicals,
display math, bevelled fractions and custom rule attributes remain outside
this subset. Check `warnings` before relying on the layout of other expressions.

For inline and display equations in horizontal body text, opt into
[Flow MathML](../math/README.md) with `--paragraph greedy` or
`--paragraph optimized`. Its [sample book](../math/field.md) uses an
embedded OpenType math font and exercises scripts, a fraction inside a
square root, matrix cells, operand selection and formula metadata.
