# ReaderCore Field Notes

This reflowable EPUB 3 packages the repository's original articles, test
passages and illustrations into a single book for comparison in ReaderCore,
KOReader and Readium-based readers. It contains no external book excerpts.
Use the same generated file in all readers.

## Build and verify

From the repository root, run these commands with Python 3.9 or later.
Both scripts work offline using only the standard library. The second
command requires a build of the reference renderer.

```sh
python3 conformance/books/build.py /tmp/reader-books
python3 conformance/books/check.py build/examples/reader-render
```

The builder prints the SHA-256 of `reader-core-field-notes.epub`. Keep the
generated book outside the source tree. ZIP entries have fixed timestamps,
permissions and order. All entries use the stored method to avoid variation
between compression libraries. The package identifier derives from the
resource names and contents. The metadata date identifies the fixture
edition and stays fixed across rebuilds.

The check creates the book twice in a temporary directory and compares bytes.
It inspects the ZIP, OPF, navigation order, local links, fragments and embedded
font bytes. It then renders every page of every spine item at the default
720 × 960 viewport with publisher styles and no additional font arguments.
It verifies chapter identity, PNG output, logical text without whitespace, glyph
coverage, actual font sources and selected SVG, note and page-break behavior.
For the German chapter it checks UTF-8 ranges against the XHTML. A generated
line-end hyphen must map to exactly zero bytes at the end of its source span.
The source XHTML suites cover more specific geometry and reading-order checks.

For independent package validation, use [W3C EPUBCheck](https://www.w3.org/publishing/epubcheck/).
This edition passed EPUBCheck 5.4.0 with zero errors and warnings. The offline
test does not install or run that tool.

```sh
epubcheck /tmp/reader-books/reader-core-field-notes.epub
```

## Compare readers

Start with publisher styles and embedded fonts enabled. Record the file
digest, reader version, layout mode, usable viewport, margins, font settings
and any overrides. Match content via the table of contents and visible text.
Page numbers can differ between readers. For example, render the illustration
in the fifth chapter using the following command.

```sh
build/examples/reader-render /tmp/reader-books/reader-core-field-notes.epub \
  --spine 5 --page 2 --output plate.png --json plate.json
```

| Spine | Source | Observation |
| --- | --- | --- |
| 1 | [Between the tides](../layout/tidepool.xhtml) | Three linked SVGs, two opposed floats and caption clearance |
| 2 | [Under the headland](../publication/paragraph.xhtml) | Justification, line endings and paragraph spacing |
| 3 | [Daily log](../publication/table.xhtml) | At 360 × 420 inspect the header and first complete row after a page turn |
| 4 | [Soundings](../publication/notes.xhtml) | Follow the marker to its note and inspect placement |
| 5 | [A tide gauge](../publication/plate.xhtml) | An inline SVG and caption between explicit page breaks |
| 6 | [Fractions](../publication/fraction.xhtml) | Check the stacked 3/7 and 2/15, select each operand and resize |
| 7 | [The water is rising.](../publication/repeated.xhtml) | Select the second occurrence in South cove, then resize |
| 8 | [Chinese](../multilingual/zh-punctuation.xhtml) | Line-edge punctuation and Latin text within Chinese |
| 9 | [Arabic](../multilingual/ar-numbers.xhtml) | Diacritics, right-to-left flow, times and the RC-27 reservation code |
| 10 | [Japanese](../multilingual/ja-vertical-ruby.xhtml) | Compare ruby placement in the horizontal and vertical paragraphs |
| 11 | [German](../multilingual/de-language.xhtml) | Accents, nested language changes and a long compound |

Spine 6 exercises the [inline MathML fraction subset](../publication/README.md#inline-fractions).
The smoke test requires both fractions to render with no warning. Spine 10
exercises vertical Japanese separately. This fixture supplies common input for
a comparison and contains no scores for other readers.

## Packaging details

The builder preserves body text, IDs, and language and script boundaries.
It adds explicit XML language metadata, rebases the external SVG links and
links a shared stylesheet whose font URLs resolve relative to that stylesheet.
It replaces the generic Latin family and Field alias with Source Serif 4.
The Arabic chapter uses XHTML `dir` instead of the CSS direction declaration.
The manifest marks inline SVG, MathML, navigation and the SVG cover. The
navigation document is outside the regular reading order.

The four faces are the checked-in [Source Serif 4](../fonts/README.md) and
[Reader Test subsets](../multilingual/README.md). Their copyright notices
and SIL Open Font License texts appear after the table of contents. The
subsets cover the test passages and are unsuitable as general reading fonts.

The offline check also creates temporary copies with IDPF and Adobe font
obfuscation. Both must select the actual publication font. The distributed
test book itself embeds the fonts without obfuscation.
