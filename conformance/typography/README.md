# Composed Letters

A small, original EPUB 3 and three standalone XHTML files exercise horizontal
typesetting. The reference renderer reads the same Source Serif 4 Regular
font in every run. The EPUB embeds the [unmodified font](../fonts/README.md)
and includes the full license in its navigation document.

## Run locally

From the repository root, use Python 3.9 or later and a build of the reference
renderer. All scripts use the standard library and work offline.

```sh
python3 conformance/typography/build.py /tmp/reader-books
python3 conformance/typography/check.py build/examples/reader-render --out /tmp/reader-results
python3 conformance/typography/check_bidi.py build/examples/reader-render
python3 conformance/typography/benchmark.py build/examples/reader-render --samples 20 --out /tmp/reader-timing
```

The first command writes `composed-letters.epub` and prints its SHA-256.
The ZIP uses stored entries, fixed timestamps and a deterministic order.
The publication identifier changes with its resources. This edition passed
EPUBCheck 5.4.0 with zero errors and warnings. To validate the package
independently, run `epubcheck /tmp/reader-books/composed-letters.epub`.

Without `--out` the check uses a temporary directory. With it, the check
retains the English first-page PNGs, whole-chapter scene reports, measured
word gaps in `metrics.json`, UTF-8 break offsets in `breaks.json` and
the seven language controls in `multilingual.json`.
For the English measurements alone, run
`python3 conformance/typography/metrics.py build/examples/reader-render`.
Add `--rich` to measure the default HTML path alone.

## Reading order and checks

| Spine | Passage | What to inspect |
| --- | --- | --- |
| 1 | [The Night Edition](press.xhtml) | Nine justified paragraphs. A quote spans the end of `#arrival` and the start of `#phone`. The check saves it in rich HTML and restores the exact source endpoints in both Flow strategies at different widths. |
| 2 | [Letters from the pier](languages.xhtml) | Each of seven paragraphs uses a different locale. The last paragraph switches between English, German and French inside nested spans. |
| 3 | [The copy desk](hyphens.xhtml) | Soft hyphens, literal ASCII hyphens, composed and decomposed accents and a long German compound. |
| 4–10 | Single-language controls | The seven paragraphs from spine 2 in order, each inheriting its language from the document root. |

The check renders all ten chapters through the normal HTML path and through
horizontal Flow with `--paragraph greedy` and `--paragraph optimized`.
It checks embedded font usage, source text, UTF-8 glyph coverage and scene
cache replay. Flow also verifies checkpoint restoration throughout the
three multi-page chapters and reports paragraph line and hyphen counts.

At 360 CSS px the checks compare actual line-end offsets with the root
controls, separate `lang` and `xml:lang` controls and a nested inline override
inside a differently tagged parent. A standalone file with no tags must
have no automatic marks. Forcing English must change the breaks of each
non-English sample. The locale pairs `pt-PT` and `pt-BR` use different
passages and share the Portuguese dictionary. These checks exercise
language selection and inheritance. They do not establish dictionary
accuracy for every word or regional spelling.

The German compound must split at known dictionary positions, with at least
two cuts at 144 and 200 px and one at 320 px. A separate Flow probe uses a
25 px text area and a sequence of decomposed letters without a fitting
syllable break. Emergency wrapping must keep each combining mark with its
base. The rich HTML path can overflow on such an unbreakable sequence.

In rich HTML a generated U+2010 suffix maps to zero source bytes. A visible
soft hyphen maps to the original two bytes of U+00AD. Flow uses a separate
generated command with node zero. The plain query `unexpected` must select
the original word including its soft hyphen, even after quote restoration
at a different width. Source checks also cover a search containing U+00AD.

## Reading direction and selection

The separate [bidi test](check_bidi.py) exercises both Flow strategies on
[Arabic and mixed numbers](../multilingual/ar-numbers.xhtml) with a real
Arabic font. It checks joining across an inline style boundary, combining
marks, number order, alignment, logical source mapping and painted highlights.
It reopens the saved quote after reflow and looks for a page boundary inside
the quote, verifying coverage across both pages. The test can use different
line and page breaks at each size.

## Paragraph strategies and diagnostics

`--paragraph greedy` and `--paragraph optimized` both select the experimental
[finite-page engine](../experiments/flow.md). In the C++ API set
`FlowOptions::paragraph` and optionally provide `paragraph_ready`. Use the
block index as a key because retries may prepare a paragraph again.
The default rich HTML engine remains available by omitting both
`--paragraph` and `--writing-mode`.

The optimizer scores possible lines using dimensionless ratios. It
penalizes excessive spacing, consecutive hyphens and an unusually short
last line. It can reduce inter-word spaces on justified non-final lines by
up to one fifth of the font's natural space. The unbroken word keeps its
shaping. A chosen discretionary break uses newly shaped fragments.
For each marked endpoint the optimizer retains alternatives with one, two
or at least three consecutive marks. This makes longer runs more expensive
while allowing narrow columns to use legal breaks in long compounds. For
an isolated word with no adjustable interior space it evaluates the unused
margin against the neighboring separator. The algorithm does not adjust
values to reproduce a particular screenshot.

The JSON report groups counters in `paragraphStats` by block. A null
`fallback` means the requested strategy ran without fallback.
`breakpoint-limit` records a paragraph exceeding 4,096 points or the
2,048-unit discretionary work budget. Oversized words reserve work for
internal fragments and allow at most 32 cuts per word. When that work
cannot fit, an oversized word can wrap at grapheme boundaries.
`candidate-limit` records 65,536 examined transitions and `no-path` means
there was no complete optimized path. The fallback is greedy. The total
`candidates` count includes any work done during that fallback.

The [benchmark](benchmark.py) runs on macOS and Linux. It alternates
strategies in new processes at each width, checking that the first page
remains stable after the last paragraph is laid out. It writes
`paragraph.md` and `paragraph.json`. First paint omits output file encoding.
Peak process memory also includes encoding and the second paint. Treat
timings as local measurements rather than portable thresholds.

## Interpreting the English measurements

The viewport height is 540 CSS px. Widths are 320, 360, 480 and 640 px,
including 24 px margins on each side. The body uses a 19 px font. The
measurement groups commands by baseline and recovers word boundaries from
the source text. It measures the distance from the final glyph advance of
one word to the first glyph origin of the next, in em. This captures spacing
applied to subsequent origins during justification. Ink overhang is outside
the scope of this measurement.

The headline is excluded. The last line of each paragraph contributes to
line and hyphen counts only. Discretionary hyphen streaks reset at paragraph
boundaries. The aggregate pools individual word gaps across widths, using
population standard deviation and the nearest-rank 95th percentile. The
check rejects nonpositive gaps and advance overflow beyond 1/64 CSS px.
It compares the two Flow strategies on this corpus, requiring lower pooled
dispersion and no increase in P95, total marks or the longest streak.
A separately laid out natural space provides the 20% shrink limit.

| Four widths combined | Rich HTML | Flow greedy | Flow optimized |
| --- | ---: | ---: | ---: |
| Lines | 339 | 339 | 336 |
| Observed word gaps | 1,739 | 1,739 | 1,736 |
| Mean gap, em | 0.4147 | 0.4156 | 0.3826 |
| Standard deviation, em | 0.1703 | 0.1711 | 0.1381 |
| P95, em | 0.7609 | 0.7627 | 0.6518 |
| Largest gap, em | 1.8174 | 1.8224 | 1.0422 |
| Discretionary marks | 92 | 91 | 82 |
| Longest streak | 3 | 3 | 3 |
| Overflowing lines | 0 | 0 | 0 |

The largest gains in this run were on narrow screens. At 640 px, the
standard deviation changed from 0.0823 to 0.0817 em between Flow strategies.
The table records one run with a fixed font. It supplies context for visual
inspection and does not set exact numerical or pixel targets.


## Multilingual paragraph checks

The [streak report](streaks.py) covers the seven single-language paragraphs
of `languages.xhtml` across the four widths. Run it separately to compare
the new executable against a previous local build.

```sh
python3 conformance/typography/streaks.py build/examples/reader-render --baseline /path/to/earlier/reader-render
```

A run of five marked lines counts once in `runsAtLeast3` and three times in
`windowsOf3`. Runs can cross pages. An isolated non-final line has no
inter-word gap, so its empty margin is invisible to the spacing distribution.
We count such lines separately and compare both strategies on the combined
corpus. Individual language samples can move in different directions.

| Seven passages at four widths | Flow greedy | Flow optimized |
| --- | ---: | ---: |
| Lines | 175 | 173 |
| Standard deviation, em | 0.1630 | 0.1496 |
| P95, em | 0.6924 | 0.6157 |
| Largest gap, em | 1.9260 | 1.1532 |
| Discretionary marks | 79 | 64 |
| Longest streak | 5 | 3 |
| Runs of three or more | 12 | 4 |
| Isolated non-final lines | 0 | 0 |

In the German passage, the longest run shortened from five to three and
the largest gap decreased. P95 increased from 0.8503 to 1.0189 em.
These observations are specific to the selected texts and font. Compare
more books and collect reader preferences before changing the default.
