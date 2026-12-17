"""Generate table cases that vary span ownership, alignment and page shape independently."""

import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from check import MODES, render
from geometry import EPS, bottom, overlap, right
from source_map import mapped, require


SIZES = ((211, 128), (320, 173), (360, 328), (416, 232), (720, 410), (500, 800))
ALIGNMENTS = ("top", "middle", "bottom")
CELL = "A long passage through the narrows at low tide. "


def chapter(layout, align, split):
    """Exercise both the sparse grid and two parallel cells with independent line heights."""
    # Deliberately place a short cell across a very tall row. Its vertical
    # alignment space can be much taller than the first page of the row.
    long_text = CELL * 7
    main = (f'<td rowspan="2" id="tower">Bell</td><td id="long">{long_text}</td>'
            if split else f'<td id="long">{long_text}</td><td rowspan="2" id="tower">Bell</td>')
    return f"""<!DOCTYPE html>
<html xmlns="http://www.w3.org/1999/xhtml" lang="en"><head><title>Station log</title>
<style>
body, p {{ font: 15px/19px serif; margin: 0; }}
table {{ width: 100%; table-layout: {layout}; border-spacing: 2px 3px; }}
td, th {{ text-align: left; font-weight: normal; padding: 3px; vertical-align: {align}; }}
th {{ background: #193d3b; color: white; }}
</style></head><body><p>At the pier</p>
<table id="record"><thead><tr><th colspan="2">Register</th></tr>
<tr><th>East</th><th>West</th></tr></thead>
<tbody><tr>{main}</tr><tr><td>Signal</td></tr>
<tr><td style="line-height:23px">{CELL * 3}</td><td>{CELL * 5}</td></tr>
<tr><td colspan="2">End of watch</td></tr></tbody></table>
<table id="second"><tbody><tr><td></td><td>{CELL * 4}</td></tr>
<tr><td colspan="2">Last reading</td></tr></tbody></table><p>Back to land</p></body></html>"""


def check(scene, source):
    width, height = scene["width"], scene["height"]
    require(not scene["warnings"] and not scene["missingGlyphs"], "Warnings or fallback glyphs")
    pages = scene["pages"]
    require(all(not p["blank"] and not p["forced"] for p in pages), "Unexpected blank page or cut")
    original = [c for c in scene["text"] if c["node"]]
    mapped({**scene, "text": original}, source)
    copies = Counter()
    occupied = set()
    active = []
    for c in sorted(scene["text"], key=lambda c: c["y"]):
        if not c["text"].strip():
            continue
        page = int((c["y"] + EPS) // height)
        require(0 <= page < len(pages) and bottom(c) <= (page + 1) * height + EPS,
                f"Line crosses page boundary {page} {c['text']}")
        require(c["x"] >= -EPS and right(c) <= width + EPS, "Line crosses side margin")
        active = [other for other in active if bottom(other) > c["y"] + EPS]
        require(not any(overlap(c, other) for other in active), f"Overlap at {c['text']}")
        active.append(c)
        if c["node"]:
            occupied.add(page)
        else:
            require(not c["begin"] and not c["end"], "Duplicate source position")
            copies[(page, c["text"])] += 1
    require(occupied == set(range(len(pages))), "Page contains only a repeated heading")
    headers = {"Register", "East", "West"}
    for page, word in copies:
        require(word in headers and all(copies.get((page, label)) == 1 for label in headers),
                "Partial or extra generated header")
    ids = {e.get("id") for e in ET.fromstring(source).iter() if e.get("id")}
    require(Counter(c["id"] for c in scene["anchors"]) == Counter(ids), "Missing or repeated anchor")
    return {"pages": len(pages), "flowResumes": scene["flowResumes"], "repeatedHeaders": len(copies) // 3}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    exe = args.exe.resolve()
    runs = []
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        path = d / "station.xhtml"
        for layout in ("auto", "fixed"):
            for align in ALIGNMENTS:
                for left in (True, False):
                    path.write_text(chapter(layout, align, left), encoding="utf-8")
                    for size in SIZES:
                        for mode in MODES:
                            name = f"{layout}/{align}/{'left' if left else 'right'}"
                            try:
                                scene = render(exe, path, name, size, mode, d / "out.png", d / "scene.json",
                                               "--resume", "--cache-replay")
                                result = check(scene, path.read_bytes())
                            except Exception as exc:
                                raise AssertionError(f"{name} {size} {mode}") from exc
                            runs.append(dict(case=name, size=size, strategy=mode, **result))
    summary = {k: sum(r[k] for r in runs) for k in ("pages", "flowResumes", "repeatedHeaders")}
    summary.update(cases=len(runs), rendererSHA256=sha256(exe.read_bytes()).hexdigest())
    print(summary)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(dict(**summary, runs=runs), indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
