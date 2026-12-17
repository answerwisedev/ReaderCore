"""Check responsive Flow columns in illustrated, tabular and vertical publications."""

import argparse
from collections import defaultdict
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
SUITES = HERE.parent
sys.path.insert(0, str(SUITES / "footnotes"))
from float_reflow import variant
from reflow import (STATION, ROOT, build, render, mapped, require,
                    check_tracks, check_fragments, slot)

# The same preferred measure and gutter give one, two or three tracks.
WIDTH, GAP = 310, 28
PROFILES = ((390, 704), (760, 505), (960, 600), (1180, 760), (1280, 520))
FILLS = ("auto", "balance", "balance-all")


def books(work):
    path = work / "illustrated-tides.epub"
    yield "tide", path, variant(path, "north", "left"), 24
    subprocess.run([sys.executable, SUITES / "tables/publication.py", work], check=True, capture_output=True)
    yield "ledger", work / "north-bank-ledger.epub", (SUITES / "tables/watch.xhtml").read_bytes(), 20
    path = work / STATION.name
    path.write_bytes(build(STATION))
    yield "station", path, (ROOT / STATION.spine[0]).read_bytes(), 24


def bottom(box):
    return box["y"] + box["height"]


def check_tide(scene, nodes, track):
    anchors = {a["id"]: a for a in scene["anchors"]}
    image, = scene["images"]
    beacon, caption = anchors["beacon"], anchors["label"]
    require(track(image) == track(beacon) == track(caption) and
            bottom(image) <= caption["y"] and bottom(caption) <= bottom(beacon) + .02 and
            abs(image["width"] * 4 - image["height"] * 3) < .02, "Split or distorted illustration")
    notes = {"short-note": "short-ref", "long-note": "long-ref"}
    require(scene["footnotesInFlow"] and {link["href"][1:] for link in scene["links"]} ==
            set(notes) | set(notes.values()), "Lost a note link or backlink")
    groups = defaultdict(lambda: defaultdict(list))
    beside = set()
    for t in scene["text"]:
        if not t["node"]:
            continue
        index = track(t)
        name = nodes[t["node"]][0]
        groups[index][name if name in notes else "body"].append(t)
        if name == "beacon":
            require(index == track(caption) and t["y"] >= caption["y"] and
                    bottom(t) <= bottom(caption) + .02, "Caption text escaped")
        elif index == track(image) and bottom(t) > beacon["y"] and t["y"] < bottom(beacon) + 12:
            require(t["x"] + .02 >= beacon["x"] + beacon["width"] + 12, "Text inside the float margin")
            beside.add(t["y"])
    for group in groups.values():
        foot = [t for name in notes for t in group[name]]
        if group["body"] and foot:
            require(max(map(bottom, group["body"])) <= min(t["y"] for t in foot) + .02, "Overlapping note")
    for name, ref in notes.items():
        spans = sorted(i for i in groups if groups[i][name])
        require(spans and spans == list(range(spans[0], spans[-1] + 1)) and
                spans[0] == track(anchors[name]) == track(anchors[ref]), "Detached or interrupted note")
    return dict(wrappedLines=len(beside))


def check_ledger(scene, chapter, nodes, track):
    # Match table text nodes to cells in source order. Only the oversize
    # row may split. Each continuation needs exactly one source-less header.
    body = ET.fromstring(chapter).find("{*}body")
    leaves = [e for e in body.iter() if e.text and e.text.strip()]
    require(len(leaves) == len(nodes), "Unexpected ledger structure")
    owners = dict(zip(leaves, sorted(nodes)))
    headers, cells = defaultdict(list), defaultdict(list)
    for t in scene["text"]:
        if not t["node"] and t["text"] not in ("-", "‐"):
            headers[track(t)].append(t)
        elif t["node"]:
            cells[t["node"]].append(t)
    rows = body.findall("{*}table/{*}tbody/{*}tr")
    starts = defaultdict(list)
    order = []
    for row in rows:
        indices = set()
        for cell in row:
            words = cells[owners[cell]]
            require(words, "Empty cell")
            for t in words:
                n = track(t)
                indices.add(n)
                starts[n].append(t["y"])
        ordered = sorted(indices)
        require(ordered == list(range(min(indices), max(indices) + 1)), "Gap in table row")
        if row.get("id") == "record":
            require({track(t) for c in row[:2] for t in cells[owners[c]]} == {ordered[0]},
                    "Record detached from time or tide")
        else:
            require(len(indices) == 1, "A short row split")
        order.extend(ordered)
    require(order == sorted(order) and sorted(headers) == sorted(starts)[1:], "Wrong row order or header runs")
    original = [t for th in body.findall("{*}table/{*}thead/{*}tr/{*}th") for t in cells[owners[th]]]
    require({track(t) for t in original} == {order[0]}, "Orphaned table header")
    headers[order[0]] = original
    for i, words in headers.items():
        require([t["text"] for t in words] == [t["text"] for t in original] and
                max(map(bottom, words)) <= min(starts[i]) + .02, "Wrong or overlapping table header")
    return dict(repeatedHeaders=len(headers) - 1)


def inspect(scene, key, source, inset, fill):
    vertical = key == "station"
    size = scene["height" if vertical else "width"] - 2 * inset
    count = max(1, (size + GAP) // (GAP + WIDTH))
    check_tracks(scene, count, GAP if count > 1 else 0, fill if count > 1 else "balance", inset=inset)
    check_fragments(scene, inset)
    pages = len(scene["pages"])
    require(not scene["warnings"] and scene["cacheBytes"] and scene["flowResumes"] == pages - 1 and
            scene["resumes"] == pages and all(not p["forced"] and not p["blank"] for p in scene["pages"]),
            "Invalid resume, cut or empty page")
    used = [[0.] * count for _ in range(pages)]
    for f in scene["flowFragments"]:
        require(f["vertical"] == vertical, "Fragment on wrong axis")
        used[f["page"]][f["column"]] = f["used"]

    def track(item):
        page, col = slot(scene, item, inset)
        require(page < pages and used[page][col] > 0, "Item outside occupied column")
        return page * count + col

    for box in scene["text"] + scene["images"] + scene["links"]:
        track(box)
    originals = [t for t in scene["text"] if t["node"]]
    nodes = mapped({**scene, "text": originals} if key == "ledger" else scene, source)
    extra = {}
    if key == "tide":
        extra = check_tide(scene, nodes, track)
    elif key == "ledger":
        extra = check_ledger(scene, source, nodes, track)
    # Compare the last original byte reached in each node on each sheet.
    # Do not depend on a particular line count, word spacing or glyph image.
    offsets = [dict() for _ in range(pages)]
    for item in originals:
        offsets[track(item) // count][item["node"]] = item["end"]
    return dict(pages=pages, occupied=len(scene["flowFragments"]), columns=count, used=used, **extra), offsets


def spread(row):
    mean = sum(row) / len(row)
    return sum((x - mean) ** 2 for x in row)


def sweep(exe, work, output):
    digest = sha256(exe.read_bytes()).hexdigest()
    rows, sources, gallery = [], {}, []
    improved = earlier = 0
    for key, book, source, inset in books(work):
        sources[book.name] = sha256(book.read_bytes()).hexdigest()
        if output:
            shutil.copyfile(book, output / book.name)
        for inline, block in PROFILES:
            w, h = (block, inline) if key == "station" else (inline, block)
            for strategy in ("greedy", "optimized"):
                for fill in FILLS:
                    case = f"{key}/{w}x{h}/{strategy}/{fill}"
                    args = ("--column-width", str(WIDTH), "--column-gap", str(GAP), "--column-fill", fill,
                            "--paragraph", strategy)
                    try:
                        preview = work / "preview.png"
                        scene = render(exe, book, 1, w, h, *args, "--cache-replay", "--resume", "--preview", preview)
                        require(preview.read_bytes() == (work / "report.png").read_bytes(), "Unstable first page")
                        stats, offsets = inspect(scene, key, source, inset, fill)
                        if fill == "auto":
                            natural, target = stats["used"], offsets
                        else:
                            require(target == offsets, "Balancing changed the confirmed source boundary")
                            for i, (before, after) in enumerate(zip(natural, stats["used"])):
                                if before == after:
                                    continue
                                require(fill == "balance-all" or i == len(natural) - 1, "Balanced early")
                                require(max(after) <= max(before) and spread(after) < spread(before), "Worse balance")
                                if fill == "balance-all":
                                    improved += 1
                                    earlier += i < len(natural) - 1
                    except Exception as error:
                        raise AssertionError(case) from error
                    rows.append(dict(case=case, **stats))
                    if output and strategy == "optimized" and inline in (390, 960, 1180) and (
                            fill == "auto" or (fill == "balance-all" and stats["columns"] > 1)):
                        images = []
                        for page in range(1, stats["pages"] + 1):
                            name = f"{key}-{inline}-{fill}-{page}.png"
                            if page > 1:
                                render(exe, book, 1, w, h, *args, "--page", str(page))
                            shutil.copyfile(work / "report.png", output / name)
                            images.append(name)
                        gallery.append(dict(key=key, book=book.name, width=w, height=h, fill=fill,
                                            images=images, used=stats["used"], columns=stats["columns"]))
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Renderer changed during measurement")
    require(improved and earlier and any(r.get("wrappedLines") for r in rows), "Unexercised balancing or wrap")
    report = dict(rendererSHA256=digest, sources=sources, cases=len(rows), pages=sum(r["pages"] for r in rows),
                  occupied=sum(r["occupied"] for r in rows), flowResumes=sum(r["pages"] - 1 for r in rows),
                  repeatedHeaders=sum(r.get("repeatedHeaders", 0) for r in rows),
                  wrappedLines=sum(r.get("wrappedLines", 0) for r in rows),
                  improvedPages=improved, improvedBeforeEnd=earlier, runs=rows)
    if output:
        (output / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        html = (HERE / "gallery.html").read_text(encoding="utf-8")
        (output / "index.html").write_text(html.replace("/*DATA*/", json.dumps(gallery)), encoding="utf-8")
    print({key: value for key, value in report.items() if isinstance(value, int)})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Write the report, EPUBs and an offline comparison gallery")
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as directory:
        sweep(args.exe.resolve(), Path(directory), args.out)
