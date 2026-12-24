# M2a nested-container sample

Sources for `nested.epub`, the M2a prototype sample of the [unified layout plan](../../../docs/统一排版内核技术方案与迁移计划.md). Generate the EPUB with `python3 build_epub.py [OUTPUT]`; the archive is deterministic and is not checked in.

The chapter places the same kinds of content in the body, in a table cell and in a nested table:

- two floated plates with prose wrapping between them and returning to full width below;
- a table that clears the floats, with a repeated header;
- a cell holding a linked picture, two paragraphs and a nested table;
- a row whose first cell runs over several pages while the second cell ends on the first.

Checks (all with the legacy layout disabled):

- `book-core/tests/m2a_nested_test.cpp` (`book_core_m2a_nested_test`): float avoidance and clearance, picture link hit, nested table bounded by its cell, per-cell continuation without lost or repeated source, cold restart from every confirmed page, and a text quote that resolves after switching to both vertical modes, a narrow viewport, large type, scrolling and reopening. It prints first-page time, chapter time and peak memory.
- `check_render.py` (`reader_render_m2a`): the same EPUB through the reference renderer in four viewports.
