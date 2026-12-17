"""Regression checks for the finite-page vertical text host and Japanese switchable chapter."""

from collections import defaultdict
from pathlib import Path
import sys
import struct
import tempfile
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
from build import ROOT, STATION, build
from check import render, require

sys.path.insert(0, str(ROOT.parents[1] / "examples/render"))
from test_paint import read_png


BODY = ET.parse(ROOT / STATION.spine[0]).find("{*}body")
QUERY = BODY.find("{*}p[@id='selection']").text
ASCII = set("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz")
OPENING = "「『（【"
CLOSING = "、。！？）」』】"


def center(item):
    return item["x"] + item["width"] / 2, item["y"] + item["height"] / 2


def group_nodes(scene):
    """Reconstruct visible DOM nodes without assuming one glyph per command."""
    nodes = defaultdict(list)
    for item in scene["text"]:
        require(item["node"] and item["runs"], f"Missing source for {item['text']}")
        require(item["end"] - item["begin"] == len(item["text"].encode()), "Non-UTF-8 range")
        require(all(r["face"] == "book:EPUB/fonts/FieldJP-Regular.otf" for r in item["runs"]),
                "Unexpected Japanese fallback")
        require(item["width"] > 0 and item["height"] > 0, f"Empty text box for {item['text']}")
        glyphs = [glyph for run in item["runs"] for glyph in run["glyphs"]]
        boundaries = {item["begin"] + len(item["text"][:i].encode()) for i in range(len(item["text"]) + 1)}
        require(all(g[1] in boundaries and g[2] in boundaries and g[1] < g[2] for g in glyphs),
                "A glyph splits a UTF-8 character")
        # Sideways groups are shaped horizontally and then rotated. Upright
        # Japanese glyphs use native vertical advances from the subset.
        advance = sum(g[6 if item["axis"] == "upright" else 5] for g in glyphs)
        extent = item["width"] if item["axis"] == "horizontal" else item["height"]
        require(abs(advance - extent) < .01, "Cell and HarfBuzz advances disagree")
        nodes[item["node"]].append(item)
    for items in nodes.values():
        items.sort(key=lambda t: t["begin"])
        require(all(a["end"] == b["begin"] for a, b in zip(items, items[1:])), "Source gap or overlap")
    source = "".join("".join(BODY.itertext()).split())
    painted = "".join("".join(t["text"] for t in scene["text"]).split())
    require(source == painted, "The source character sequence changed")
    return nodes


def node_with(nodes, value):
    found = [items for items in nodes.values() if "".join(t["text"] for t in items) == value]
    require(len(found) == 1, f"Expected one node for {value}")
    return found[0]


def extent(items):
    left = min(t["x"] for t in items)
    top = min(t["y"] for t in items)
    right = max(t["x"] + t["width"] for t in items)
    bottom = max(t["y"] + t["height"] for t in items)
    return left, top, right, bottom


def check_ruby(nodes, vertical):
    for ruby in BODY.findall(".//{*}ruby"):
        base, reading = node_with(nodes, ruby.text), node_with(nodes, ruby.findtext("{*}rt"))
        require(max(t["size"] for t in reading) < min(t["size"] for t in base), "Full-size ruby")
        x, y, right, bottom = extent(base)
        rx, ry, rr, rb = extent(reading)
        # Both vertical progressions annotate on the physical right.
        if vertical:
            require(rx >= (x + right) / 2 and min(bottom, rb) > max(y, ry), f"Displaced ruby {ruby.text}")
        else:
            require(rb <= (y + bottom) / 2 and min(right, rr) > max(x, rx), f"Displaced ruby {ruby.text}")


def check_selection(scene, nodes, direction):
    selected = node_with(nodes, QUERY)
    require(scene["selection"]["text"] == QUERY, "Quote text changed")
    require(scene["selection"]["start"] == [selected[0]["node"], selected[0]["begin"]], "Wrong quote start")
    boxes = scene["highlights"]
    require(len(boxes) > 1, "Quote should wrap")
    for item in selected:
        x, y = center(item)
        require(any(box["x"] <= x <= box["x"] + box["width"] and
                    box["y"] <= y <= box["y"] + box["height"] for box in boxes),
                f"Quote missed a cell at {x}, {y}")
    if not direction:
        require(any(b["width"] > b["height"] for b in boxes), "Missing horizontal highlight")
        return
    require(any(b["height"] > b["width"] for b in boxes), "Missing vertical highlight")
    advances = wraps = 0
    for first, second in zip(selected, selected[1:]):
        x, y = center(first)
        xx, yy = center(second)
        if int(y // scene["height"]) != int(yy // scene["height"]):
            continue
        if abs(xx - x) < 1:
            require(yy > y, "Cells should advance downward")
            advances += 1
        else:
            require(direction * (xx - x) > 0 and yy < y, "Incorrect column progression")
            wraps += 1
    require(advances and wraps, "Quote did not exercise both vertical axes")


def check_columns(scene):
    columns = defaultdict(list)
    for item in scene["text"]:
        if item["size"] < 16:  # Ruby is checked separately.
            continue
        x, y = center(item)
        columns[(int(y // scene["height"]), round(x))].append(item)
    for key, items in columns.items():
        column = "".join(t["text"] for t in sorted(items, key=lambda t: t["y"])).strip()
        if column:
            require(column[0] not in CLOSING and column[-1] not in OPENING,
                    f"Forbidden punctuation break at {key} in {column}")


def inspect(scene, direction):
    mode = {-1: "vertical-rl", 1: "vertical-lr", 0: "horizontal-tb"}[direction]
    require(scene["layoutEngine"] == "flow" and scene["writingMode"] == mode, "Wrong writing mode")
    require(not scene["warnings"], scene["warnings"])
    require(len(scene["pages"]) > 1 and all(not p["forced"] and not p["blank"] for p in scene["pages"]),
            "Unexpected chapter pagination")
    nodes = group_nodes(scene)
    for item in scene["text"]:
        axis = item["axis"]
        if not direction:
            require(axis == "horizontal", f"Rotated horizontal text {item['text']}")
        elif ASCII.intersection(item["text"]):
            require(axis == "sideways", f"Upright Latin text or digits {item['text']}")
        elif any("一" <= c <= "鿿" or "ぁ" <= c <= "ん" for c in item["text"]):
            require(axis == "upright", f"Rotated Japanese text {item['text']}")
    check_ruby(nodes, direction != 0)
    check_selection(scene, nodes, direction)
    if direction:
        check_columns(scene)


def punctuation(scene):
    # Glyph IDs must reflect vertical substitutions, beyond merely moving the cells.
    result = {}
    for item in scene["text"]:
        for run in item["runs"]:
            for glyph, start, end, *_ in run["glyphs"]:
                text = item["text"].encode()[start - item["begin"]:end - item["begin"]].decode()
                if text in "「」『』（）、。":
                    result[(item["node"], start, text)] = glyph
    return result


def check_spread(layout, page, quote, first):
    width, height = first["width"], first["height"]
    one = read_png(page)
    second = layout("auto", "--load-quote", quote, "--page", "2")
    two = read_png(page)
    spread = layout("auto", "--load-quote", quote, "--spread", "rtl")
    require(struct.unpack_from(">II", page.read_bytes(), 16) == (2 * width, height), "Wrong spread size")
    right, left = spread["fragments"]
    require(right["source"] == first["fragments"][0]["source"] and
            left["source"] == second["fragments"][0]["source"] and
            right["destination"]["x"] == width and left["destination"]["x"] == 0, "Wrong RTL mapping")
    require(spread["selection"] == first["selection"] == second["selection"], "Spread changed a quote")
    full = read_png(page)
    for y in range(height):
        for x in range(width):
            if full(x, y) != two(x, y) or full(x + width, y) != one(x, y):
                raise AssertionError(f"RTL spread changed page pixels near ({x}, {y})")


def check_continuous(layout, quote, vertical, page):
    scroll = layout("auto", "--load-quote", quote, "--continuous")
    require(scroll["page"] == 0 and scroll["sceneWidth"] > scroll["width"] and
            scroll["sceneHeight"] == scroll["height"], "Vertical scroll should extend horizontally")
    require(scroll["selection"] == vertical["selection"], "Scroll mode changed the selection")
    check_selection(scroll, group_nodes(scroll), -1)
    viewport, = scroll["fragments"]
    offset = viewport["source"]["x"]
    require(abs(offset + scroll["width"] - scroll["sceneWidth"]) < .01,
            "Continuous vertical-rl must start at the right edge")

    # A complete first-screen quote has the same position after translating
    # the long horizontal canvas back to viewport coordinates.
    query = "春の終わりに"
    paged = layout("auto", "--highlight", query, "--save-quote", quote)
    visible = layout("auto", "--continuous", "--load-quote", quote)
    require(paged["selection"] == visible["selection"] and
            len(visible["highlights"]) == len(paged["highlights"]) > 0, "Lost opening quote")
    painted = read_png(page)
    for a, b in zip(paged["highlights"], visible["highlights"]):
        require(abs(a["x"] - (b["x"] - offset)) < .01 and
                all(abs(a[k] - b[k]) < .01 for k in ("y", "width", "height")), "Moved opening quote")
        # The first visible highlight must be painted. Discard dark glyphs.
        left, top = int(a["x"]), int(a["y"])
        right, bottom = int(a["x"] + a["width"]), int(a["y"] + a["height"])
        require(any(r > 220 and r > blue + 25 for y in range(top, bottom) for x in range(left, right)
                    for r, _, blue, _ in [painted(x, y)]), "Invisible first-screen highlight")


def run(exe, tmp):
    path = tmp / STATION.name
    path.write_bytes(build(STATION))
    quote = tmp / "selection.bin"
    preview = tmp / "preview.png"
    page = tmp / "report.png"

    def layout(mode, *args, index=1, width=480, height=640):
        return render(exe, path, index, width, height, "--writing-mode", mode, *args)

    direct = layout("auto", "--preview", preview)
    first_png = page.read_bytes()
    require(direct["earlyPreview"] and 0 < direct["previewCommands"] < len(direct["text"]),
            "Preview was not emitted before the whole chapter")
    require(first_png == preview.read_bytes(), "First-page preview differs from final PNG")
    replay = layout("vertical-rl", "--resume", "--cache-replay")
    require(replay["flowCheckpointBytes"] > 0, "No finite-page layout checkpoint was restored")
    require(replay["resumes"] == len(replay["pages"]), "Not every page boundary resumed")
    require(replay["cacheBytes"] > 0 and page.read_bytes() == first_png, "Resumed page pixels changed")
    for key in ("pages", "text", "anchors", "fragments", "warnings", "glyphs"):
        require(direct[key] == replay[key], f"Resumed cache differs in {key}")

    vertical = layout("auto", "--highlight", QUERY, "--save-quote", quote)
    check_spread(layout, page, quote, vertical)
    reverse = layout("vertical-lr", "--resume", "--load-quote", quote, width=560, height=720)
    horizontal = layout("horizontal-tb", "--resume", "--load-quote", quote, width=600, height=720)
    compare = layout("auto", "--highlight", QUERY, index=2, width=600, height=720)
    for scene, direction in ((vertical, -1), (reverse, 1), (horizontal, 0), (compare, 0)):
        inspect(scene, direction)
        require(scene["selection"] == vertical["selection"], "Quote anchor changed across modes")
    require(horizontal["text"] == compare["text"], "Explicit horizontal differs from the horizontal chapter")
    upright, flat = punctuation(vertical), punctuation(horizontal)
    changed = {key[2] for key in upright.keys() & flat.keys() if upright[key] != flat[key]}
    require(set("「」、。") <= changed, f"Missing vertical punctuation alternatives {changed}")
    check_continuous(layout, quote, vertical, page)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check_vertical.py /path/to/reader-render")
    with tempfile.TemporaryDirectory() as tmp:
        run(Path(sys.argv[1]).resolve(), Path(tmp))
    print("Verified Japanese directions, substitutions, ruby, quotes, preview, replay, spreads and scrolling.")
