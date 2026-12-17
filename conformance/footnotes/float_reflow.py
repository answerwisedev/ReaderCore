"""Verify an illustration sharing the page with both short and carried footnotes."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
from coast_reflow import CHAPTER, COAST, QUERY, SIZES, build, examine, mapped, render, require

# Move the same illustration through the story, before each call and inside
# the long note's continuation. Retain the publication resources and fonts.
POSITIONS = ("north", "ledger", "south")
GUTTER = 12


def variant(path, position, side):
    edge = f"0 {GUTTER}px {GUTTER}px 0" if side == "left" else f"0 0 {GUTTER}px {GUTTER}px"
    figure = (f'<figure id="beacon" style="float:{side};width:108px;margin:{edge}">'
              '<img src="../images/beacon.svg" alt="灯塔"/>'
              '<figcaption id="label">北堤的灯塔</figcaption></figure>\n').encode()
    marker = f'<p id="{position}">'.encode()
    require(CHAPTER.count(marker) == 1, "Missing source marker")
    chapter = CHAPTER.replace(marker, figure + marker)
    path.write_bytes(build(COAST, chapters={COAST.spine[0]: chapter}))
    return chapter


def check(scene, chapter, position, side, height):
    mapping = mapped(scene, chapter)
    result = examine(scene, height, mapping)
    anchors = {a["id"]: a for a in scene["anchors"]}
    image, = scene["images"]
    figure, caption = anchors["beacon"], anchors["label"]

    def bottom(box):
        return box["y"] + box["height"]

    def sheet(box):
        return int(box["y"] // height) + 1

    page = sheet(figure)
    require(image["src"].endswith("/beacon.svg") and sheet(image) == sheet(caption) == page and
            image["y"] >= figure["y"] and bottom(image) <= caption["y"] and
            bottom(caption) <= bottom(figure) + .01 and bottom(figure) + GUTTER <= page * height + .01,
            "Split, clipped or missing captioned image")
    require(abs(image["width"] * 4 - image["height"] * 3) < .01, "Changed image aspect ratio")
    left = figure["x"] - (GUTTER if side == "right" else 0)
    right = left + figure["width"] + GUTTER
    beside = set()
    for item in scene["text"]:
        if item["node"] and mapping[item["node"]][0] == "beacon":
            require(sheet(item) == page and caption["y"] <= item["y"] and
                    bottom(item) <= bottom(caption) + .01 and item["x"] >= caption["x"] and
                    item["x"] + item["width"] <= caption["x"] + caption["width"] + .01,
                    "Caption text escaped the figure")
            continue
        if sheet(item) != page or bottom(item) <= figure["y"] or item["y"] >= bottom(figure) + GUTTER:
            continue
        require(item["x"] + item["width"] <= left + .01 or item["x"] >= right - .01,
                "Text inside the image or its margin")
        beside.add(item["y"])
    result.update(figure=page, paragraph=sheet(anchors[position]), beside=len(beside))
    return result


def run(exe, work, samples):
    runs, gallery = [], {}
    if samples:
        samples.mkdir(exist_ok=True, parents=True)
    for position in POSITIONS:
        for side in ("left", "right"):
            key = f"{position}-{side}"
            book = work / (key + ".epub")
            chapter = variant(book, position, side)
            saved = None
            for width, height in SIZES:
                for strategy in ("greedy", "optimized"):
                    case = f"{key}/{width}x{height}/{strategy}"
                    args = ("--paragraph", strategy)
                    quote = work / "quote.bin"
                    flags = ("--load-quote", quote) if saved else ("--highlight", QUERY, "--save-quote", quote)
                    try:
                        scene = render(exe, book, 1, width, height, *args, "--cache-replay", "--resume",
                                       "--preview", work / "preview.png", *flags)
                        info = check(scene, chapter, position, side, height)
                        if saved:
                            require(saved == scene["selection"], "Changed selection in carried note")
                        saved = scene["selection"]
                        if position == "south" and (width, height) == (568, 320):
                            # The long note must not postpone a float until the note ends.
                            long = info["notePages"]["long"]
                            require(long[0] < info["figure"] < long[-1] and info["beside"],
                                    "Continuation monopolized the page")
                        if samples and strategy == "optimized" and (position, width, height) in (
                                ("north", 360, 520), ("south", 568, 320)):
                            (samples / book.name).write_bytes(book.read_bytes())
                            gallery[key] = info
                            for page in range(1, info["pages"] + 1):
                                rendered = render(exe, book, 1, width, height, *args, "--page", str(page))
                                require(rendered["page"] == page and rendered["images"] == scene["images"],
                                        "Sample changed the illustration placement")
                                (samples / f"{key}-{page}.png").write_bytes((work / "report.png").read_bytes())
                        runs.append(dict(case=case, **info))
                    except Exception as error:
                        raise AssertionError(case) from error
    moved = sum(r["paragraph"] < r["figure"] for r in runs)
    require(moved and any(r["paragraph"] < r["figure"] and r["beside"] for r in runs),
            "No paragraph continued beside a deferred figure")
    if samples:
        require(len(gallery) == 4, "Missing left or right float sample")
        template = Path(__file__).with_name("float_gallery.html").read_text(encoding="utf-8")
        (samples / "index.html").write_text(template.replace("/*SAMPLES*/", json.dumps(gallery)), encoding="utf-8")
    return dict(cases=len(runs), pages=sum(r["pages"] for r in runs), textBeforeFigure=moved,
                flowResumes=sum(r["flowResumes"] for r in runs), rendererSHA256=sha256(exe.read_bytes()).hexdigest(),
                runs=runs)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--samples", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        report = run(args.exe.resolve(), Path(tmp), args.samples)
    print({k: v for k, v in report.items() if k != "runs"})
    if args.out:
        args.out.parent.mkdir(exist_ok=True, parents=True)
        args.out.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
