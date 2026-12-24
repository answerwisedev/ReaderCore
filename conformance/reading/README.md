# Reading order and speech

In *The Bell at Low Tide* the first note sits below the page that cites it.
In the source it follows the final paragraph. The lighthouse has a description
and a separate caption. A painted masthead is decorative. Read the chapter in
source order, including the description and caption once each. Switch notes
and ruby on independently. Changing the page size can move a highlight onto
another sheet without changing the words being read.

## Try the sample

Build [reader-render](../../examples/render/README.md), then run these
commands from the repository root with Python 3.9 or newer.

~~~sh
exe=build-reference/examples/reader-render
out=build-reference/layout/reading
python3 conformance/reading/check.py "$exe" --out "$out"
"$exe" "$out/the-bell-at-low-tide.epub" --mode reader --width 360 --height 500 \
  --font-size 18 --reading-order --read-ruby --read-footnotes \
  --output "$out/bell.png" --json "$out/bell.json"
~~~

Open `index.html` locally. Select a line or an illustration, press up or
down for adjacent steps and left or right to turn pages. The gallery uses the
renderer’s [JSON rectangles](../../examples/render/README.md#reading-order-and-speech)
and PNGs. It only offers playback when the browser lists a matching
[local voice](https://developer.mozilla.org/en-US/docs/Web/API/SpeechSynthesisVoice/localService).
The button reads one selected step. A step can be part of a sentence.
No audio is bundled with this book.

[check.py](check.py) reads the authored XHTML independently of the renderer.
It checks all four choices of notes and ruby with continuous layout and ReaderCore,
two viewport widths and two font sizes. For each page it checks cache replay,
resume and the on-page positions of selected source words and artwork.
The default sequence contains 18 steps. Including both extras yields 20.
Each profile checks that requesting semantics leaves its own render unchanged.
Different profiles can have different line breaks and page counts.

The optional browser checks use the [Playwright setup](../fixed/browser.md).
They simulate voice availability, errors and cancellation without playing
sound. Run the separate CLI tests for fixed spreads, standalone SVG and HTML.

~~~sh
node conformance/reading/check_gallery.cjs "$out"
python3 examples/render/test_reading.py "$exe"
~~~

## Native integration

Override `bool wants_reading_order() const` on the host's
[`Platform`](../../book-core/include/book/core/html_document.h) to return
`true` before layout. Collection is off by default. Check
`scene.reading_order` before constructing a
[`ReadingIndex`](../../book-core/include/book/core/html_reading.h).
Keep the immutable scene alive while using either index below. Reuse the
indices throughout a speech session and discard callbacks from an old layout.

```cpp
#include <book/core/html_reading.h>

using namespace bookcore::html;

struct Narration {
    ReadingIndex order;
    SceneTextIndex positions;
    std::vector<ReadingStep> steps;

    explicit Narration(const Scene& scene, ReadingOptions options = {})
        : order(scene), positions(scene), steps(order.sequence(options)) {}

    std::vector<TextGeometry> on_word(std::size_t step, std::uint32_t first,
                                      std::uint32_t end) const {
        const auto id = steps.at(step).node;
        if (order.node(id).role != ReadingRole::Text) return order.highlights(id);
        auto range = order.speech_range(id, first, end, SpeechUnit::Utf16Units);
        if (!range) return {};
        return positions.selection_geometry(range->start, range->end);
    }
};
```

- Each step carries a one-based node number, a normalized string and the
  separator to **prepend** when joining steps. Preserve adjacent parts of a
  word across markup, spaces between words and line breaks between blocks.
  Group by language using `order.node(id).language`. If you concatenate steps,
  subtract the step's start within the utterance before calling `on_word`.
- Callback offsets are half-open and relative to one step's text. A host
  reporting byte positions can pass `SpeechUnit::Utf8Bytes`. The core maps
  collapsed spaces and removed soft hyphens back to the original bytes.
  It rejects split UTF-8 scalars, split surrogate pairs and empty ranges.
  Generated descriptions have no word offsets into the book.
- `find_id` looks up an element. `at` locates the text leaf at an original
  DOM position. `ranges` returns the source ranges of a subtree, including
  those replaced by a label. `highlights` returns scene coordinates.
  Apply the page fragment or [fixed page transform](../fixed/README.md)
  and any nested scroll offset to get screen coordinates. An off-screen
  item can have no visible box. Reused images need an unambiguous match
  between their element anchor and the drawn image.
- Keep a book and chapter identity plus a text quote or an element ID for
  resuming. Resolve the target on the new scene. Page numbers and semantic
  node numbers are local to a layout. See the
  [reflow and Unicode tests](../../book-core/tests/html_reading_test.cpp).

## Boundaries

The reading tree covers common book roles, EPUB note links and a subset of
ARIA names and visibility rules. A directly referenced hidden label can name
a visible heading. Labels follow one level of ID references. Decorative
images, page markers, backlinks and hidden content are excluded from ordinary
speech. Original decoded text is retained for source lookup. Search and copy
can therefore include text that is absent from speech.

Author-provided alternatives take priority for equations. With no alternative,
the collector supplies linear notation for common MathML structures.
Use [MathNavigator](../math/README.md) for localized operand navigation.
Hosts provide speech synthesis, media playback, focus management and the
platform screen reader bridge. This sample does not assess full ARIA or
EPUB accessibility conformance.

Scene cache v36 carries the optional tree. Projected windows share it and
retain the full chapter's decoded text. Include the collection option in
the host cache key and rebuild older snapshots. The tree permits 500,000
nodes, 256 levels and 16 MiB of combined IDs, languages, labels and targets.
A field is limited to 64 KiB and a language to 128 bytes. Collection can
reject oversized input. A host can explicitly retry without semantics.
