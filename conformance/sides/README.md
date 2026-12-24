# Physical pages and EPUB binding

Run the reference renderer against two local EPUBs. This suite needs Python 3.9+
and the [reference host](../../examples/render/README.md).

```sh
python3 conformance/sides/check.py build-reference/examples/reader-render --out build-reference/layout/sides
```

Open `build-reference/layout/sides/index.html` locally. The optional
`node conformance/sides/check_gallery.cjs build-reference/layout/sides` check
uses Playwright with Chromium and WebKit. It checks offline resources,
original image dimensions, opening page placement and page labels.

The script adds four forced openings to the first chapter of each
[experimental book](../experiments/README.md). The original sources stay
unchanged. *Tide Notebook* uses horizontal Chinese, long notes and LTR
progression. *Seaside Station* uses vertical Japanese, ruby and RTL
progression. Each package keeps its original reading direction. The host also
tests an override in the opposite direction.

The 48 cases cover two publications, three viewport sizes, both paragraph
strategies, both directions and both starting sides. For each setting we check
the author's four openings, all continuation pages and the physical preview.
We restore both cursors at their respective boundaries. At fixed layout inputs
the same text, image, anchor and link records must work across all four binding
combinations. Each viewport can produce its own line breaks and page count.

A physical blank advances the sheet side and leaves the source offset
untouched. The same is true for a leading blank. The last sheet carries
content. The spread examples show the first recto alone, then pairs starting
on verso. A host opening an individual chapter in the middle of a book should
pass the next physical side from the preceding chapter. The CLI defaults
to recto and does not paginate earlier spine items.

See [page layout](../experiments/pages.md) for the source and physical page
contract. The native tests also cover conflicting breaks, row groups, bookmarks,
continuous mode, pending notes, resource changes and checkpoint rejection.
