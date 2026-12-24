"""What the 36 pinned cases have to show. Changes require review and positive assertions."""

import re

# Laid out without the property named by the diagnostic.
APPROXIMATED = {20: "grid-template-columns", 21: "transform"}


def check_content(n, body, scene, text):
    # The 36 pinned snippets have plain text with no entities. A video paints
    # its poster instead of its fallback. Style nodes never contribute text.
    visible = re.sub(r"<(style|video)\b[^>]*>.*?</\1>", "", body)
    expected = re.sub(r"<[^>]+>|\s", "", visible)
    assert text == expected, (n, text, expected)
    assert not scene["missingGlyphs"]
    if n in (6, 7, 14, 15, 19, 26, 27):
        assert any(i["src"].endswith("swell.svg") and i["width"] > 0 and i["height"] > 0
                   for i in scene["images"])
    if n in (7, 25, 27, 30):
        target = "n" if n == 30 else "b"
        assert any(link["href"] == "#" + target and link["width"] > 0 and link["height"] > 0
                   for link in scene["links"])
        assert any(a["id"] == target for a in scene["anchors"])


def check_pages(n, scene):
    items = {t["text"]: t for t in scene["text"]}

    def x(text):
        return items[text]["x"]

    def y(text):
        return items[text]["y"]

    if n == 1:
        # Painted 24px to the right; the fixture body has no margin.
        assert x("Alpha") == 24, x("Alpha")
    if n == 2:
        # Out of flow against the page: Body keeps its place.
        assert x("Floating") == 100 and y("Floating") >= 100 and y("Body") < 100, (x("Floating"), y("Floating"))
    if n == 3:
        assert x("Alpha") == 10 and y("Alpha") >= 20, (x("Alpha"), y("Alpha"))
    if n == 9:
        # Alpha at the right edge of the 140px float, Beta beside it.
        assert x("Alpha") == 80 and x("Beta") >= 140, (x("Alpha"), x("Beta"))
    if n == 11:
        # Two balanced columns: the margin at the break is dropped.
        assert x("Beta") > x("Alpha") and y("Beta") == y("Alpha"), (x("Beta"), y("Beta"), y("Alpha"))
    if n == 10:
        # Beta flows beside the floated table.
        assert x("Beta") > x("Alpha") and abs(y("Beta") - y("Alpha")) < 20, (x("Alpha"), x("Beta"))
    if n == 12:
        assert y("Alpha") < y("Beta"), (y("Alpha"), y("Beta"))
    if n == 16:
        # A basic flex row: Beta follows Alpha on the same line.
        assert y("Beta") == y("Alpha") and x("Beta") > x("Alpha"), (x("Alpha"), x("Beta"))
    if n == 4:
        letter = next(t for t in scene["text"] if t["text"] == "A")
        rest = next(t for t in scene["text"] if t["text"] == "lpha")
        assert letter["height"] > rest["height"] and letter["x"] < rest["x"]
    if n == 8:
        assert y("Note") > y("Alpha")
    if n == 6:
        # The picture sits in the first cell, before the second cell's text.
        assert scene["images"][0]["x"] + scene["images"][0]["width"] <= x("Cell")
    if n == 7:
        # The picture is its link's hotspot.
        assert all(scene["images"][0][k] == scene["links"][0][k]
                   for k in ("x", "y", "width", "height"))
    if n == 29:
        assert items["Inner"]["width"] > 0
    if n == 15:
        # The marker image sits in the outside gutter, before the text.
        marker = scene["images"][0]
        assert marker["src"].endswith("swell.svg") and marker["x"] + marker["width"] <= x("Alpha")
    if n == 17:
        # An atomic inline-block; Beta follows its 126 px border box.
        assert x("Alpha") >= 3 and x("Beta") >= 126
    if n == 19:
        # The repeating background image is tiled from its box's corner.
        tiles = scene["images"]
        assert tiles and all(i["src"].endswith("swell.svg") for i in tiles)
        assert min(i["y"] for i in tiles) <= items["Alpha"]["y"]
    if n == 22:
        assert x("Left") < x("Alpha") < x("Right")
    if n == 23:
        assert y("Beta") >= y("Alpha") + items["Alpha"]["height"]
    if n == 24:
        assert scene["columns"]["count"] == 2 and x("Alpha") < x("Beta")
    if n == 26:
        assert x("Alpha") < scene["images"][0]["x"] < x("Beta")
    if n == 27:
        assert all(scene["images"][0][k] == scene["links"][0][k]
                   for k in ("x", "y", "width", "height"))
    if n == 28:
        assert x("Alpha") < x("Beta") and y("Alpha") == y("Beta")
    if n == 30:
        assert scene["links"][0]["footnote"] and y("Note") > y("Alpha")
    if n in (31, 32):
        assert x("Alpha") > x("Beta")
    if n == 33:
        assert any(v["role"] == "mfrac" for v in scene["math"][0]["nodes"])
    if n == 34:
        assert scene["writingMode"] == "vertical-rl" and x("Beta") < x("Alpha")
    if n == 35:
        assert scene["writingMode"] == "vertical-lr" and x("Beta") > x("Alpha")
    if n == 36:
        assert len(scene["pages"]) == 2
        assert y("Alpha") < scene["pages"][1]["top"] <= y("Beta")
