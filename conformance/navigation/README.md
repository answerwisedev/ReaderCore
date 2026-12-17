# Navigate a mixed-layout EPUB

The first six items in [the sample book](publication.py) use the original
pages from [The Long Way Home](../fixed/README.md). The afterword reflows.
Its navigation document has a nested table of contents, a list of landmarks
and a list of print pages. The marker for print page 7 is an empty span
immediately before the word “Kingfishers”.

## Try it

Build the [reference renderer](../../examples/render/README.md). Run the
following commands from the ReaderCore root with Python 3.9 or later.

~~~sh
exe=build-reference/examples/reader-render
out=build-reference/layout/navigation
python3 conformance/navigation/check.py "$exe" --out "$out"
"$exe" "$out/the-long-way-home-notes.epub" --spine 7 --navigation \
  --mode reader --font-size 18 --width 360 --height 500 \
  --output "$out/chapter.png" --json "$out/chapter.json"
~~~

Open the generated `index.html` directly. Choose the chapter title, its
subsection or print page 7, then change width or type size. The two columns
show the physical page containing the same source word in continuous
layout with page slicing and in finite-page Flow. Page numbers are local
to the chapter. They can differ between engines and viewports.

[check.py](check.py) verifies all three targets against the first text
command of each passage. An empty marker used to stay on the previous line
when its next word wrapped across a page boundary. The test checks both the
physical page and the visible highlight at that word after cache replay and
resume. It also checks missing targets, a percent-encoded ID, both sides of
a fixed spread and output without navigation. The optional [browser
check](check_gallery.cjs) uses the same Playwright setup as the
[fixed-page comparison](../fixed/browser.md).

~~~sh
node conformance/navigation/check_gallery.cjs "$out"
~~~

## Native integration

The [package parser](../../book-core/include/book/core/epub_publication.h)
loads the three lists in one pass over the navigation document.
`PublicationOpenOptions::read_navigation = false` skips all of them.
A missing table of contents can fall back to the NCX without losing the
other lists. When the NCX is read, its page list can supply a missing one.
All lists share the node and expanded output budgets. The default expanded
text budget is 32 MiB, including the resolved paths and compatibility hrefs.

Keep labels as strings. Look up a chosen entry by its position in the
tree, since a printed label can repeat. A single chapter can occur
more than once in the spine. The index retains every occurrence in
reading order, including non-linear items. It owns its data and must
outlive any borrowed spans. Native indices start at zero. The
[CLI report](../../examples/render/README.md#epub-navigation) counts from one.

```cpp
#include "book/core/epub_publication.h"
#include "book/core/html_interaction.h"

void follow(const bookcore::epub::NavigationNode& entry,
            const bookcore::epub::NavigationIndex& index,
            auto&& load, auto&& show_start, auto&& show_box,
            auto&& choose_occurrence, auto&& unavailable) {
    if (!entry.target) { unavailable(); return; }
    const auto& target = *entry.target;
    const auto items = index.spine_indices(target);
    if (items.empty()) { unavailable(); return; }
    if (items.size() > 1) { choose_occurrence(items); return; }
    const auto spine = items.front();
    if (target.fragment.empty()) { show_start(spine); return; }
    const bookcore::html::Scene& scene = load(spine);
    const bookcore::html::SceneInteractionIndex positions(scene);
    const auto anchor = positions.element_anchor(target.fragment);
    if (anchor) show_box(spine, anchor->bounds);
    else unavailable();
}
```

Create a `bookcore::epub::NavigationIndex` from the opened publication.
For a link from a page, call `resolve_navigation_href(link.href, item.href)`
with the original link and the normalized referring document. For a parsed
entry, use `entry.target` directly. Its resource path and fragment have each
been decoded once. Splitting the compatibility string `entry.href` at a
literal hash would lose part of a path containing an encoded hash.

The box belongs to the document. Use the current page fragments or
`FixedPlacement::project` to display it. Resolve the target again after
reflow. In body text, an inline span marked with `epub:type="pagebreak"`
or `role="doc-pagebreak"` follows the next painted source run. A marker
with no following text can lack a Flow anchor. The rich renderer can
retain the element's original placement. Avoid assuming that an ID has
a position inside a hidden subtree, independent SVG, note or table.

This sample covers EPUB navigation and position recovery. It does not
provide a screen-reader tree, spoken output, a CFI interpreter or a
media overlay player. The relevant EPUB structures are described in
[EPUB 3.3, Navigation Document](https://www.w3.org/TR/epub-33/#sec-nav).
