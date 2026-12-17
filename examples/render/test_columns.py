"""Offline probes for page-local Flow columns in the reference host."""

import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
from test_paint import read_png


SUITES = Path(__file__).resolve().parents[2] / "conformance"
JP = SUITES / "experiments/fonts/FieldJP-Regular.otf"
AR = SUITES / "multilingual/fonts/ReaderTestArabic-Regular.ttf"
CSS = "column-count:2; column-gap:20px; column-fill:auto; column-rule:2px solid #a32176;"
EPS = .02


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def slot(scene, item, inset=0):
    """Return the physical page slot and reading-order column of this source box."""
    columns = scene["columns"]
    vertical = scene["writingMode"] != "horizontal-tb"
    page, y = divmod(item["y"], scene["height"])
    pos = (y if vertical else item["x"]) - inset
    size = item["height"] if vertical else item["width"]
    index, inner = divmod(pos + EPS, columns["width"] + columns["gap"])
    require(0 <= index < columns["count"] and inner + size <= columns["width"] + 2 * EPS,
            f"Column overflow or text in gutter at {item}")
    require(item["x"] >= inset - EPS and item["x"] + item["width"] <= scene["width"] - inset + EPS and
            y >= inset - EPS and y + item["height"] <= scene["height"] - inset + EPS, f"Box beyond page at {item}")
    return int(page), int(columns["count"] - 1 - index if columns["reverse"] else index)


def check_tracks(scene, count, gap, fill, reverse=False, inset=0):
    c = scene["columns"]
    axis = scene["width"] if scene["writingMode"] == "horizontal-tb" else scene["height"]
    require((c["count"], c["fill"], c["reverse"]) == (count, fill, reverse), c)
    require(abs(c["gap"] - gap) < EPS and abs(count * c["width"] + (count - 1) * gap + 2 * inset - axis) < EPS, c)


def check_fragments(scene, inset=0):
    vertical = scene["writingMode"] != "horizontal-tb"
    block = (scene["width"] if vertical else scene["height"]) - 2 * inset
    columns = scene["columns"]
    occupied = []
    end = 0
    for track in scene["flowFragments"]:
        key = (track["page"], track["column"])
        require(key == slot(scene, track, inset) and (not occupied or occupied[-1] < key), track)
        require(end <= track["begin"] < track["end"], f"Overlapping command ranges {track}")
        end = track["end"]
        extent, measure = (track["width"], track["height"]) if vertical else (track["height"], track["width"])
        require(abs(extent - block) < EPS and abs(measure - columns["width"]) < EPS, track)
        require(0 < track["used"] <= block + EPS, f"Invalid occupied extent {track}")
        occupied.append(key)
    require(set(occupied) == {slot(scene, t, inset) for t in scene["text"]}, "Incorrect occupied columns")


def rows(word="Apricot"):
    return "".join(f'<p id="r{i}">{word}</p>' for i in range(27))


def positions(scene):
    anchors = {a["id"]: a for a in scene["anchors"]}
    ordered = [slot(scene, anchors[f"r{i}"]) for i in range(27)]
    require(ordered == sorted(ordered) and ordered[0] == (0, 0) and (0, 1) in ordered,
            f"Wrong logical column sequence {ordered}")
    require(ordered[-1][0] == len(scene["pages"]) - 1, "Trailing page without source rows")
    require(not ordered[-1][0] or scene["earlyPreview"], "No early preview")
    require(len({t["node"] for t in scene["text"]}) == len(ordered), "Missing row")
    nodes = dict(zip(sorted({t["node"] for t in scene["text"]}), ordered))
    for item in scene["text"]:
        require(slot(scene, item) == nodes[item["node"]], "Anchor detached from text")
    for track in scene["flowFragments"]:
        expected = 24 * ordered.count((track["page"], track["column"]))
        require(abs(track["used"] - expected) < EPS, f"Used extent should cover {expected} px of rows")
    return ordered


def test(exe, directory):
    source, output, preview, report = (directory / n for n in ("input.xhtml", "page.png", "preview.png", "scene.json"))

    def render(body, *args, css=CSS, size=(480, 240), reject=False, direct=False):
        source.write_text('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Columns</title><style>'
                          'body,p,aside{margin:0;padding:0;font:16px/24px serif;orphans:1;widows:1}'
                          f'body{{{css}}}</style></head><body>{body}</body></html>', encoding="utf-8")
        for target in (output, preview, report):
            target.unlink(missing_ok=True)
        audit = () if direct else ("--preview", preview, "--resume", "--cache-replay")
        result = subprocess.run([exe, source, "--width", str(size[0]), "--height", str(size[1]),
                                 "--output", output, "--json", report, *audit, *args], cwd=directory,
                                timeout=20, capture_output=True, text=True)
        if reject:
            require(result.returncode > 0 and result.stderr and not output.exists(), args)
            return
        require(result.returncode == 0, (args, result.stderr))
        scene = json.loads(report.read_bytes())
        if direct:
            return scene
        require(scene["layoutEngine"] == "flow" and scene["cacheBytes"] and scene["previewCommands"],
                "Missing Flow diagnostics")
        require(not scene["warnings"] and not scene["missingGlyphs"], scene["warnings"])
        pages = scene["pages"]
        require(all(not p["blank"] for p in pages), "Unexpected parity blank")
        require(scene["resumes"] == len(pages), "Physical page restoration skipped")
        if scene["page"]:
            require(all(not p["forced"] for p in pages), "Clipping on a paged column")
            require(scene["flowResumes"] == len(pages) - 1, "Flow must resume once per non-final page")
            check_fragments(scene)
        else:
            # Scrolling paints one viewport. Its diagnostic page map may use
            # geometric cuts because Flow supplied no internal page boundaries.
            require(not scene["flowFragments"] and scene["flowResumes"] == 0 and len(scene["fragments"]) == 1 and
                    scene["fragments"][0]["source"]["height"] == size[1], "Incorrect scrolling viewport")
        if not scene["selection"]:
            require(output.read_bytes() == preview.read_bytes(), "Preview changed after final pagination")
        return scene

    for flag, value in (("--columns", "-1"), ("--columns", "2.5"), ("--columns", "65"),
                        ("--column-gap", "-1"), ("--column-gap", "nan"), ("--column-width", "10px"),
                        ("--column-width", "inf"), ("--column-fill", "even")):
        render(rows(), flag, value, reject=True)

    auto = render(rows(), "--paragraph", "greedy")
    check_tracks(auto, 2, 20, "auto")
    order = positions(auto)
    middle = round(auto["columns"]["width"] + auto["columns"]["gap"] / 2)
    require(read_png(output)(middle, auto["height"] // 2)[:3] == (163, 33, 118), "Missing solid column rule")
    first = output.read_bytes()
    cold = render(rows(), "--paragraph", "greedy", direct=True)
    require(first == output.read_bytes() and all(cold[key] == auto[key] for key in
            ("columns", "flowFragments", "anchors", "text", "pages", "fragments")), "Cache replay changed a column")
    width = render(rows(), "--writing-mode", "auto", css=CSS.replace("column-count:2", "column-width:200px"))
    require(width["columns"] == auto["columns"] and width["text"] == auto["text"], "CSS width resolution")
    tail = order[-1][0]
    require(order.count((tail, 0)) > 1 and (tail, 1) not in order, "Auto fill did not leave a short tail")
    for fill in ("balance", "balance-all"):
        balanced = render(rows(), "--column-fill", fill, "--columns", "2", "--paragraph", "optimized")
        check_tracks(balanced, 2, 20, fill)
        ordered = positions(balanced)
        require(ordered[-1] == (tail, 1) and abs(ordered.count((tail, 0)) - ordered.count((tail, 1))) <= 1,
                f"Uneven final columns for equal lines {ordered}")
    override = render(rows(), "--column-width", "118.5", "--column-gap", "16.5")
    check_tracks(override, 3, 16.5, "auto")
    positions(override)
    limited = render(rows(), "--columns", "4", "--column-width", "170")
    check_tracks(limited, 2, 20, "auto")
    require(positions(limited) == order, "Width did not constrain count")
    reset = render(rows(), "--columns", "0")
    require(reset["columns"]["count"] == 1 and reset["columns"]["width"] == 480,
            "An automatic host width and count should reset publisher columns")
    gapless = render(rows(), "--columns", "2", "--column-gap", "0", css="column-fill:auto;")
    check_tracks(gapless, 2, 0, "auto")

    rtl = render(rows("المحطة"), "--columns", "2", "--font", AR, css=CSS + "direction:rtl;")
    check_tracks(rtl, 2, 20, "auto", True)
    positions(rtl)
    for writing in ("vertical-rl", "vertical-lr"):
        vertical = render(rows("窓を開けると"), "--writing-mode", writing, "--font", JP, size=(240, 480))
        check_tracks(vertical, 2, 20, "auto")
        positions(vertical)
        words = vertical["text"]
        sign = 1 if writing == "vertical-lr" else -1
        second = next(t for t in words if t["node"] != words[0]["node"])
        require(sign * (second["x"] - words[0]["x"]) > 0, "Wrong vertical line progression")

    calls = ('<p>Moon <a id="r1" role="doc-noteref" href="#n1">[1]</a></p>'
             '<p style="break-before:column">Sun <a id="r2" role="doc-noteref" href="#n2">[2]</a></p>'
             '<aside id="n1" role="doc-footnote">Silver</aside><aside id="n2" role="doc-footnote">Gold</aside>')
    notes = render(calls, "--columns", "2")
    anchors = {a["id"]: a for a in notes["anchors"]}
    require(notes["footnotesInFlow"] and len(notes["pages"]) == 1, "Column break forced a new page")
    for i in (1, 2):
        call, note = anchors[f"r{i}"], anchors[f"n{i}"]
        require(slot(notes, call) == slot(notes, note) == (0, i - 1) and note["footnote"] and note["y"] > call["y"],
                "Footnote separated from its column")

    phrase = " ".join(f"Branch {i} bears a little fruit." for i in range(1, 31))
    text = f'<p>{phrase}</p>'
    quote = directory / "quote.bin"
    selected = render(text, "--columns", "2", "--highlight", phrase, "--save-quote", quote)
    require(selected["selection"]["text"] == phrase, "Column or page break changed selected text")
    covered = {slot(selected, box) for box in selected["highlights"]}
    require({(0, 0), (0, 1), (1, 0)} <= covered, "Quote did not cross both column and page boundaries")
    reopened = render(text, "--columns", "3", "--load-quote", quote, "--paragraph", "optimized")
    require(reopened["selection"] == selected["selection"], "Quote coordinates changed across column reflow")

    single = render(rows(), "--columns", "0", "--column-width", "0", "--continuous")
    scroll = render(rows(), "--columns", "3", "--continuous")
    require(single["columns"]["count"] == scroll["columns"]["count"] == 1 and
            single["text"] == scroll["text"] and scroll["columns"]["width"] == 480,
            "Continuous layout retained page columns")


if __name__ == "__main__":
    with TemporaryDirectory() as work:
        test(Path(sys.argv[1]).resolve(), Path(work))
    print("Verified column geometry, filling, rule, direction, notes, quotes, preview and restoration.")
