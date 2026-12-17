"""Offline checks of flow relationships. No screenshots or device coordinates are golden files."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parent
CASES = ("float-left", "float-right", "float-both", "float-clear", "inline", "caption", "tidepool")
PROFILES = (("wide", 720, 960), ("narrow", 390, 844), ("large", 720, 960))
EPS = 0.01  # roundoff in a single layout's logical coordinates


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def right(box):
    return box["x"] + box["width"]


def bottom(box):
    return box["y"] + box["height"]


def check_geometry(name, scene):
    require(scene["missingGlyphs"] == 0 and scene["glyphs"] > 0, "incomplete text")
    require(not scene["warnings"], scene["warnings"])
    require(all(not p["forced"] for p in scene["pages"]), "unexpected geometric cut")
    anchors = {a["id"]: a for a in scene["anchors"]}
    images = sorted(scene["images"], key=lambda r: (r["y"], r["x"]))
    text = [r for r in scene["text"] if r["text"].strip()]
    body = ET.parse(ROOT / (name + ".xhtml")).find("{http://www.w3.org/1999/xhtml}body")
    expected = "".join("".join(body.itertext()).split())
    source = sorted(text, key=lambda t: (t["node"], t["begin"]))
    require("".join("".join(t["text"] for t in source).split()) == expected, "source text changed")
    for item in text + images:
        require(item["width"] > 0 and item["height"] > 0, f"empty box {item}")
        require(item["x"] >= -EPS and right(item) <= scene["width"] + EPS,
                f"horizontal overflow at {item['y']}")
        require(bottom(item) <= scene["sceneHeight"] + EPS, f"clipped content at {item['y']}")

    def lines(block, caption=None):
        area = anchors[block]
        rows = {}
        for run in text:
            y = run["baseline"]
            if not area["y"] <= y < bottom(area):
                continue
            if caption and caption["y"] <= y < bottom(caption) and run["x"] < right(caption):
                continue
            rows.setdefault(y, []).append(run)
        require(rows, f"{block} has no visible text")
        return [rows[y] for y in sorted(rows)]

    def flow(block, left=None, east=None, caption=None):
        rows = lines(block, caption)
        for obstacle, side in ((left, "left"), (east, "right")):
            if obstacle is None:
                continue
            area = anchors[block]
            edge = obstacle["x"] - area["x"] if side == "left" else right(area) - right(obstacle)
            require(abs(edge) < EPS, f"{block} float left its {side} edge")
            beside, reclaimed = False, False
            for row in rows:
                y = row[0]["baseline"]
                first, last = min(r["x"] for r in row), max(right(r) for r in row)
                intrudes = first < right(obstacle) - EPS if side == "left" else last > obstacle["x"] + EPS
                if obstacle["y"] <= y < bottom(obstacle):
                    require(not intrudes, f"{block} overlaps {side} float at y={y}")
                    beside = True
                elif y >= bottom(obstacle) and intrudes:
                    reclaimed = True
            require(beside, f"{block} did not wrap beside {side} float")
            # A short final line need not reach into a former float's area.
            if side == "left" or name in ("float-right", "float-both"):
                require(reclaimed, f"{block} did not reclaim space below {side} float")

    def figure(key, caption, image):
        area, cap = anchors[key], anchors[caption]
        require(area["y"] <= image["y"] and bottom(image) <= cap["y"] + EPS and
                bottom(cap) <= bottom(area) + EPS, f"{caption} outside figure or on image")
        require(area["x"] <= image["x"] and right(image) <= right(area) + EPS,
                f"{key} image outside figure")
        return area, cap

    if name == "float-left":
        west, = images
        flow("flow", left=west)
    elif name == "float-right":
        east, = images
        flow("flow", east=east)
    elif name == "float-both":
        west, east = images
        require(right(west) < east["x"], "opposing floats overlap")
        flow("flow", west, east)
    elif name == "float-clear":
        require(len(images) == 4, "missing float")
        for key, im in zip(("clear-left", "clear-right", "clear-both", "clear-both"), images):
            require(anchors[key]["y"] >= bottom(im) - EPS, f"{key} still beside float")
            require(abs(lines(key)[0][0]["x"] - anchors[key]["x"]) < EPS, f"{key} still indented")
    elif name == "inline":
        require(len(images) == 3, "missing inline image")
        for key, im in zip(("baseline", "middle", "text-bottom"), images):
            row = lines(key)[0]
            require(row[0]["x"] < im["x"] < row[-1]["x"], f"{key} outside text flow")
            for run in row:
                require(right(run) <= im["x"] + EPS or run["x"] >= right(im) - EPS,
                        f"{key} text overlaps image")
            base = row[0]["baseline"]
            if key == "baseline":
                require(abs(bottom(im) - base) < EPS, "image off baseline")
            elif key == "middle":
                require(row[0]["y"] < im["y"] + im["height"]/2 < base < bottom(im),
                        "middle outside text ascent")
            else:
                require(bottom(im) > base and im["y"] < base, "missing descender alignment")
    elif name == "caption":
        image, = images
        area, cap = figure("specimen", "caption", image)
        flow("flow", left=area, caption=cap)
    elif name == "tidepool":
        _, west, east = images
        area, cap = figure("pool", "pool-caption", west)
        flow("inlet", left=area, caption=cap)
        flow("shelter", east=east)


def run(exe, case, output, profile, width, height):
    styles = [] if profile == "wide" else ["--styles", ROOT / (profile + ".css")]
    def render(*flags):
        png, report = output / "page.png", output / "scene.json"
        subprocess.run([exe, ROOT / (case + ".xhtml"), "--font", ROOT.parent / "fonts/SourceSerif4-Regular.otf",
                        "--width", str(width), "--height", str(height), "--continuous", "--output", png,
                        "--json", report, *styles, *flags], check=True, timeout=30, stdout=subprocess.DEVNULL)
        return json.loads(report.read_bytes()), png.read_bytes()

    original, pixels = render()
    check_geometry(case, original)
    preview = output / "preview.png"
    replay, replay_pixels = render("--preview", preview, "--cache-replay")
    require(replay["cacheBytes"] > 0, "empty cache")
    for key in ("anchors", "images", "text", "pages", "fragments", "warnings"):
        require(original[key] == replay[key], f"{case} cached {key} changed")
    # Identical binary, font bytes, input and viewport. Never compare device screenshots.
    require(pixels == replay_pixels == preview.read_bytes(), f"{case} preview/cache changed paint")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check.py /path/to/reader-render")
    with tempfile.TemporaryDirectory() as tmp:
        for case in CASES:
            for profile in PROFILES:
                try:
                    run(Path(sys.argv[1]).resolve(), case, Path(tmp), *profile)
                except AssertionError as error:
                    raise AssertionError(f"{case}/{profile[0]}: {error}") from error
    print(f"Passed {len(CASES)} illustrated layouts across {len(PROFILES)} profiles")
