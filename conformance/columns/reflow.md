# Column reflow across three EPUBs

This optional sweep uses a built reference CLI, Python 3.9+ and local test
assets. Run from the ReaderCore root.

```sh
python3 conformance/columns/reflow.py build-reference/examples/reader-render \
  --out /tmp/reader-columns-reflow.json
```

The script rebuilds the existing EPUB fixtures in a temporary directory. It
selects a complete paragraph once per chapter, then loads the saved quote
after each change in viewport, column count, fill or paragraph strategy.

| Book and chapter | Selected paragraph | Additional observations |
|---|---|---|
| [Tide Notebook](../experiments/coast/harbor.xhtml) | `letter-middle` | Mixed Chinese and Latin text, a short note and a long letter continued across columns |
| [Field Cards, The Cabinet of Greens](../footnotes/index-cards.xhtml) | `order` | Two short notes and a second call to the first note |
| [Field Cards, The Rain Book](../footnotes/rain-book.xhtml) | `first` | Long English note containing multiple paragraphs |
| [Seaside Station](../experiments/japanese/vertical.xhtml) | `selection` | Japanese vertical-rl, including ruby and sideways Latin text in the chapter |

Each chapter runs in five profiles, both paragraph strategies and all three
fill modes, for 120 layouts. The viewport profiles are 568 × 320, 720 × 540,
900 × 600, 1024 × 768 and 420 × 560 CSS pixels. The two widest use three
columns, the others two. The vertical chapter swaps width and height. The
gap is 20 CSS pixels throughout. The suite accounts for the publisher's
existing symmetrical page insets of 20 or 24 pixels.

## What the checks cover

- Source commands and glyph ranges must map back to the original UTF-8 DOM
  nodes, even when footnotes appear out of source order. Quotes retain their
  selected text and original endpoints. Every selected text command must
  have highlight coverage in its own column.
- The column boxes, command ranges, occupied extents, text and link hit areas
  must respect reading order and the available page area. Every chapter
  must exercise a quote spanning more than one column somewhere in the sweep.
- Each note starts in the column of its first call. Continued fragments
  must occupy consecutive columns. Body and note text in the same column
  must remain separate. Both citation and return targets must survive.
- Every run requests a preview, scene cache replay and a cold cursor restore
  at each non-final content boundary. The [small CLI checks](../../examples/render/test_columns.py)
  also compare a first-page PNG with its preview and an independent cold render.

The JSON includes hashes of the renderer and EPUBs, saved DOM selections and
one row per layout. `selectionSlots` and `notes` use zero-based
`[content page, logical column]` pairs. `crossColumns` includes the
`crossPages` cases. `notes` in the summary counts distinct targets per
layout, including a target only once when multiple calls share it.
`continuedNotes` counts targets using multiple columns. Counts depend on
the resulting layout. No particular page number or break position is required.
