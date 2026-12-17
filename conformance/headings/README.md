# Keeping a heading with its opening line

Run from the ReaderCore root with Python 3.9 or newer and a built `reader-render`.
The layout checks use the Python standard library and repository fixtures only.

```sh
python3 conformance/headings/check.py build-reference/examples/reader-render
```

Each short heading in these examples has room to start a section on a fresh
page. The test reads the XHTML siblings to find its first paragraph, skipping
any intervening figure and caption. It maps the visible text back to UTF-8
source ranges and checks that the full heading and the paragraph's first real
line share a page. For Japanese vertical text the first column must be to the
left of the heading. A footnote continuation, a caption and a generated hyphen
cannot stand in for that line.

## Coverage

- The six Chinese editions come directly from
  [float_reflow.py](../footnotes/float_reflow.py). Each places the lighthouse
  on the left or right at one of three locations in *Tide Notebook*. The
  existing illustration, gutter, citation, return link, note continuation and
  selection checks run on the same scenes.
- The English edition adds two section headings to a temporary copy of
  [The Cabinet of Greens](../footnotes/index-cards.xhtml) and uses the pinned
  Source Serif font. The Japanese edition adds three headings to both
  orientations of [Seaside Station](../experiments/japanese/vertical.xhtml)
  and renders the vertical spine item. The source fixtures stay unchanged.
- The default matrix runs both paragraph strategies on all eight editions
  at seven viewport sizes, for 112 layouts. Every run checks preview, cache
  replay, restoration at each nonfinal page boundary, text bounds, heading
  and paragraph anchors, and a saved selection across sizes and strategies.
- `--extended` adds portrait and landscape phones and tablets for the four
  gallery editions. Each of six widths uses the full viewport height and
  two reduced heights, with a 320 px floor. The extended matrix totals 256
  layouts. The test derives page numbers and geometry anew on every run.

The 568 × 320 landscape example places a float in the source between the
南湾 heading and the paragraph starting 风停后. The long footnote must still be
in progress on the illustration page, with some text beside the image. The
illustration may move to a later page. These checks cover feasible short
headings only. They make no general claim about headings taller than a page
or explicit page breaks.

## Compare two renderers offline

```sh
python3 conformance/headings/check.py build-reference/examples/reader-render \
  --before /path/to/previous/reader-render --extended --out /tmp/reader-headings
```

Use a previous build that supports the same CLI and report fields. The
comparison permits detached headings in the previous build and checks source
hashes, saved selection endpoints and opening paragraph coordinates between
builds. `report.json` records both renderer hashes, layout totals, the actual
heading and paragraph pages, and the number of detached headings. This
count includes each occurrence across sizes and strategies.

Open `index.html` locally to compare the four samples. Switch strategies,
locate the heading or opening line, turn adjacent pages on either side, or
hide the markers and open a clean PNG. The gallery includes the relevant
pages and their immediate neighbors. The page counters refer to each full
chapter. `--out` also works without `--before` for a single-renderer gallery.
Keep the output directory together when moving it.

With Playwright, Chromium and WebKit already installed, the optional browser
check runs against local files at desktop and phone widths. It checks page
navigation, marker placement, image loading and the absence of remote requests.

```sh
node conformance/headings/check_gallery.cjs /tmp/reader-headings
```
