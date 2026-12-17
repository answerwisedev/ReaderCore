# Nested flowing blocks

[The borrowed shell](../layout/shore.xhtml) places a floated SVG inside a
paragraph, quotation, section and capped article. Resize the page to see the
image follow the quotation's content width. Later lines regain the full
paragraph width after the bottom of the float.

From the repository root with a built reference renderer, run

```sh
exe=build-reference/examples/reader-render
python3 conformance/nested/check.py "$exe"
python3 conformance/nested/sweep.py "$exe" nested-sweep.json
node conformance/nested/compare.cjs "$exe" nested.json
```

The first command is also registered as `reader_render_nested` in CTest.
It checks anonymous text around block children, anchors, a figure, a table,
columns, vertical tracks, forced breaks and two independently painted frames
across pages. The sweep uses five widths, three heights, four font sizes
and both float directions. It checks the text sequence ignoring whitespace,
anchor identities, body bounds, non-overlap with the image, replay and
checkpoint recovery.

The final command requires Playwright with Chromium and WebKit. Each engine
measures the left edge and width of five named blocks and the image at five
viewport widths. The report includes raw values for both engines and the
native renderer. The subpixel tolerance applies only to the test. Glyphs,
line endings and physical pixels can differ. The browsers do not check
pagination or resume behavior.
