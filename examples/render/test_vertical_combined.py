"""Check inline horizontal cells, partial selections and ruby on both sides."""

from collections import defaultdict
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from test_paint import read_png


SUITES = Path(__file__).resolve().parents[2] / "conformance"
FONT = SUITES / "experiments/fonts/FieldJP-Regular.otf"
EPS = .04
STYLES = """
    .two { text-combine-upright:digits 2; }
    .three { text-combine-upright:digits 3; }
    .four { text-combine-upright:digits 4; }
    .all { text-combine-upright:all; }
    .mark { color:#bd1435; }
    .over { ruby-position:over; }
    .under { ruby-position:under; }
"""
HTML = """<html xmlns="http://www.w3.org/1999/xhtml" lang="ja">
<head><title>海辺</title><style>
body { margin:16px; font:32px/2 serif; color:#123c42; }
p { margin:0; } rt { font-size:0.5em; }""" + STYLES + """
</style></head><body>
<p>駅<span class="mark four">2026</span>年<span class="mark two">4</span>月<span class="mark two">12</span>日</p>
<p>海<span class="mark three">345</span>線<span class="mark all">RC</span>線<span class="two">789</span></p>
<p><ruby class="over">海<rt>うみ</rt>辺<rt>べ</rt></ruby>の駅</p>
<p><ruby class="under">防<rt>ぼう</rt>波<rt>は</rt>堤<rt>てい</rt></ruby>の上</p>
</body></html>"""


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def glyphs(item):
    return [g for r in item["runs"] for g in r["glyphs"]]


def check_cells(scene, expected):
    vertical = scene["writingMode"] != "horizontal-tb"
    combined = [t for t in scene["text"] if t["axis"] == "combined"]
    require([t["text"] for t in combined] == (expected if vertical else []), "Wrong combination groups")
    for item in scene["text"]:
        if item["axis"] != "combined":
            require(item["scaleX"] == 1 and (vertical or item["axis"] == "horizontal"), "Unexpected transform")
            continue
        gs = glyphs(item)
        require(len(gs) == len(item["text"]) and all(g[5] > 0 and g[6] == 0 for g in gs), "Wrong shaping axis")
        require(abs(item["height"] - item["size"]) < EPS and abs(item["width"] - item["size"]) < EPS,
                "Expected one physical em cell")
        scale = item["scaleX"]
        natural = sum(g[5] for g in gs)
        require(0 < scale <= 1 and natural * scale <= item["width"] + EPS, "Cell overrun")
        require(item["originX"] >= item["x"] - EPS and
                item["originX"] + natural * scale <= item["x"] + item["width"] + EPS,
                "Paint origin escaped the cell")
        if len(gs) == 4:
            require(natural > item["width"] and scale < 1, "Lost natural advances of the year")
    return combined


def check_ruby(scene, html):
    """Follow XML text nodes, including the tail after each annotation."""
    items = defaultdict(list)
    for t in scene["text"]:
        if t["node"]:
            items[t["node"]].append(t)
    ids = iter(sorted(items))
    vertical = scene["writingMode"] != "horizontal-tb"
    def extent(text):
        if not text or not text.strip():
            return None
        tokens = items[next(ids)]
        require("".join(t["text"] for t in tokens) == text, f"Lost source text {text!r}")
        return (min(t["x"] for t in tokens), min(t["y"] for t in tokens),
                max(t["x"] + t["width"] for t in tokens), max(t["y"] + t["height"] for t in tokens))

    def visit(el):
        base = extent(el.text)
        for child in el:
            if child.tag.endswith("}rt"):
                reading = extent(child.text)
                over = el.get("class") != "under"
                x, y, right, bottom = base
                rx, ry, rr, rb = reading
                if vertical:
                    good = min(bottom, rb) > max(y, ry) and (rx >= right - EPS if over else rr <= x + EPS)
                else:
                    # Rows stand apart by their fonts' ascent and descent, which
                    # are a little less than the em boxes reported here.
                    good = min(right, rr) > max(x, rx) and (rb <= y + 2 if over else ry >= bottom - 2)
                require(good, f"Misplaced ruby {child.text}: {base} and {reading}")
            else:
                visit(child)
            base = extent(child.tail)
    visit(ET.fromstring(html).find("{*}body"))
    require(next(ids, None) is None, "Unexpected text nodes")


def check_ink(file, scene):
    """The only red ink comes from marked cells on this unhighlighted page."""
    top = scene["pages"][scene["page"] - 1]["top"]
    cells = [t for t in scene["text"] if t["axis"] == "combined" and top <= t["y"] < top + scene["height"]]
    pixel = read_png(file)
    ink = defaultdict(list)
    # Use pixel centers and allow one antialiased edge. No stored raster or
    # device-dependent glyph measurements are needed.
    for row in range(scene["height"]):
        for col in range(scene["width"]):
            r, g, b, a = pixel(col, row)
            # Crimson cells have more blue than green. The station EPUB
            # also prints ruby in brown, with the opposite channel order.
            if a and r > max(g, b) + 32 and b > g + 4:
                x, y = col + .5, row + .5 + top
                for i, cell in enumerate(cells):
                    if (cell["x"] - 1 <= x < cell["x"] + cell["width"] + 1 and
                            cell["y"] - 1 <= y < cell["y"] + cell["height"] + 1):
                        ink[i].append((x, y))
                        break
                else:
                    raise AssertionError(f"Red ink outside combined cells at {x}, {y}")
    for i, cell in enumerate(cells):
        dots = ink[i]
        require(dots, f"Empty cell {cell['text']}")
        ys = [y for _, y in dots]
        require(max(ys) - min(ys) >= .4 * cell["height"], "Vertical glyph scale changed")
        for glyph in glyphs(cell):
            left = cell["originX"] + glyph[3] * cell["scaleX"]
            right = left + glyph[5] * cell["scaleX"]
            require(any(left <= x < right for x, _ in dots), f"Missing horizontal ink in {cell['text']}")
    return len(cells)


def check_partial(scene):
    match = scene["selection"]
    year, = [t for t in scene["text"] if t["text"] == "2026" and t["axis"] == "combined"]
    start = year["begin"]
    require(match["text"] == "02" and match["start"] == [year["node"], start + 1] and
            match["end"] == [year["node"], start + 3], "Wrong digit range")
    for i, g in enumerate(glyphs(year)):
        x = year["originX"] + (g[3] + g[5] / 2) * year["scaleX"]
        y = year["y"] + year["height"] / 2
        covered = any(b["x"] <= x <= b["x"] + b["width"] and b["y"] <= y <= b["y"] + b["height"]
                      for b in scene["highlights"])
        require(covered == (i in (1, 2)), "Partial highlight must cover only the two middle digits")


def test(exe, work):
    chapter, report, output, preview, quote = (work / f for f in ("cells.xhtml", "scene.json", "page.png", "first.png", "02.bin"))
    chapter.write_text(HTML, encoding="utf-8")
    def render(mode, *flags):
        for f in (output, report, preview):
            f.unlink(missing_ok=True)
        subprocess.run([exe, chapter, "--font", FONT, "--writing-mode", mode, "--width", "500", "--height", "420",
                        "--output", output, "--json", report, *flags], cwd=work, check=True, timeout=20)
        data = json.loads(report.read_bytes())
        require(data["writingMode"] == mode and not data["warnings"] and not data["missingGlyphs"], mode)
        return data

    selected = None
    for mode in ("vertical-rl", "vertical-lr", "horizontal-tb"):
        direct = render(mode, "--preview", preview)
        require(len(direct["pages"]) == 1 and output.read_bytes() == preview.read_bytes(), "Unstable preview")
        cells = check_cells(direct, ["2026", "4", "12", "345", "RC"])
        check_ruby(direct, HTML)
        if cells:
            require(check_ink(output, direct) == len(cells), "Incomplete ink check")
            sideways = "".join(t["text"] for t in direct["text"] if t["axis"] == "sideways")
            require("789" in sideways, "A digit run above the limit was split")
        flags = ("--load-quote", quote) if selected else ("--highlight", "02", "--save-quote", quote)
        replay = render(mode, "--cache-replay", "--resume", *flags)
        require(replay["cacheBytes"] and direct["text"] == replay["text"], "Cached transforms changed")
        if cells:
            check_partial(replay)
        selected = selected or replay["selection"]
        require(selected == replay["selection"], "Saved selection moved between writing modes")


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        test(Path(sys.argv[1]).resolve(), Path(tmp))
    print("Verified combined cells, ruby pairs, digit selection, ink, cache and both vertical directions.")
