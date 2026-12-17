# Multilingual layout fixtures

These four short XHTML documents have stable element IDs for inspecting layout,
highlight geometry and scene-cache replay. Run from the repository root after
building the examples. Python's standard library and the checked-in fonts are
sufficient. Rendering and verification work offline.

```sh
python3 conformance/multilingual/check.py build/examples/reader-render
```

The check uses publisher styles at 480 × 640 and 360 × 540 CSS pixels and
reader mode at 480 × 640 with a 26 px font. It verifies that the same UTF-8
source range stays selected after reflow. The Japanese and German queries
also occur in an invisible title. Matches must count visible occurrences,
including a second Japanese occurrence before a ruby annotation.

Each of the 15 combinations runs twice to compare geometry, UTF-8 glyph
ranges, highlights and PNG bytes before and after scene serialization with
the same executable. The check verifies the subset font digests and rejects
missing glyphs. PNGs from different platforms may differ.

| Document | What to inspect | Limits |
| --- | --- | --- |
| [Chinese](zh-punctuation.xhtml) | `#punctuation` wraps quoted dialogue. `#mixed` switches between Chinese and Latin faces around a page number and a title. `#paired` contains a double dash. | Checks the line edges of this passage only. |
| [Arabic](ar-numbers.xhtml) | `#joining` uses combining marks. `#digits` reads right to left with left-to-right 123, ٤٥٦ and 07:30. `#isolate` embeds RC-27. | Inspect the entire visual line as well as individual run directions. |
| [Japanese](ja-vertical-ruby.xhtml) | `#horizontal` places a smaller reading above 海辺. `#vertical` requests top-to-bottom text in columns progressing to the left. | **Known limitation.** Both writing-mode declarations currently produce warnings and horizontal fallback. The check explicitly reports this gap. A successful run does not establish vertical layout support. |
| [German](de-language.xhtml) | `#marks` exercises accented letters. `#nested` switches to English, then French, then back. `#hyphenation` contains a compound. | Checks every word against the DOM, including UTF-8 glyph ranges and the zero-byte suffix of an automatic hyphen. [Composed Letters](../typography/README.md) also compares actual breaks by language. |

To inspect a page, supply the four fonts in the same order used by the check.

```sh
d=conformance/multilingual
build/examples/reader-render "$d/ar-numbers.xhtml" --width 480 --height 640 \
  --font conformance/fonts/SourceSerif4-Regular.otf \
  --font "$d/fonts/ReaderTestSC-Regular.otf" --font "$d/fonts/ReaderTestJP-Regular.otf" \
  --font "$d/fonts/ReaderTestArabic-Regular.ttf" \
  --highlight '٤٥٦' --output arabic.png --json arabic.json
```

## Font sources and reproduction

The **Reader Test** fonts are modified subsets for these fixtures and remain
under the SIL Open Font License 1.1. Keep the corresponding license and
copyright notices with each subset. The Latin face is the unchanged
[Source Serif 4](../fonts/README.md) shared with the illustrated fixtures.

| Family | Upstream source | Copyright and license |
| --- | --- | --- |
| Reader Test SC | [Noto Sans SC Regular](https://github.com/notofonts/noto-cjk/blob/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/SubsetOTF/SC/NotoSansSC-Regular.otf) | © 2014–2021 Adobe. [OFL](fonts/LICENSE-CJK.txt) |
| Reader Test JP | [Noto Sans JP Regular](https://github.com/notofonts/noto-cjk/blob/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/SubsetOTF/JP/NotoSansJP-Regular.otf) | © 2014–2021 Adobe. [OFL](fonts/LICENSE-CJK.txt) |
| Reader Test Arabic | [Noto Sans Arabic Regular](https://github.com/notofonts/noto-fonts/blob/ffebf8c1ee449e544955a7e813c54f9b73848eac/hinted/ttf/NotoSansArabic/NotoSansArabic-Regular.ttf) | Copyright 2015–2021 Google LLC. Copyright 2018 The Noto Project Authors. [OFL](fonts/LICENSE-Arabic.txt) |

[build_fonts.py](build_fonts.py) pins the upstream revisions and SHA-256 values.
It subsets from each document's body, includes the layout closure of reachable
glyphs across scripts and features, and renames the family and PostScript
identifiers. It checks the retained character maps, GSUB substitutions and
GPOS positioning features. The original copyright and license name records
are preserved. See [SHA256SUMS](SHA256SUMS) for the resulting files.

To check byte-for-byte reproducibility, run the following in this directory
using a Python virtual environment. The command fetches the pinned originals.
For offline use add `--source-dir PATH` with the three upstream filenames.

```sh
python3 -m pip install fonttools==4.60.2
python3 build_fonts.py --check
```

When changing the fixture text, run `python3 build_fonts.py` to regenerate
the subsets. Review the changes and update the manifest with
`shasum -a 256 fonts/* > SHA256SUMS`.
