"""Exercise selections and promoted footnotes across columns in three existing EPUBs."""

import argparse
from collections import defaultdict
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as ET


sys.dont_write_bytecode = True
SUITES = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(SUITES / "experiments"), str(SUITES / "typography"), str(SUITES.parent / "examples/render")]
from check import COAST, STATION, ROOT, build, render, require
from source_map import mapped
from test_columns import check_fragments, check_tracks, slot


# (inline size, block size, number of columns). Transpose for vertical writing.
PROFILES = ((568, 320, 2), (720, 540, 2), (900, 600, 3), (1024, 768, 3), (420, 560, 2))
GAP = 20


def books(work):
    coast, station = work / COAST.name, work / STATION.name
    coast.write_bytes(build(COAST))
    station.write_bytes(build(STATION))
    # Field Cards has its own builder and font manifest.
    notes = SUITES / "footnotes"
    subprocess.run([sys.executable, notes / "publication.py", work], check=True, capture_output=True)
    cards = work / "field-cards.epub"
    # The insets match each book's publisher stylesheet. Each quote is a
    # whole paragraph with no inline markup, in either a note or the body.
    yield coast, 1, ROOT / COAST.spine[0], 24, "letter-middle", {"short-note": "short-ref", "long-note": "long-ref"}
    yield cards, 1, notes / "index-cards.xhtml", 20, "order", {"n1": "r1", "n2": "r2"}
    yield cards, 2, notes / "rain-book.xhtml", 20, "first", {"n4": "r4"}
    yield station, 1, ROOT / STATION.spine[0], 24, "selection", {}


def inspect(scene, source, inset, notes, quote, vertical, count, fill):
    pages = scene["pages"]
    require(scene["writingMode"] == ("vertical-rl" if vertical else "horizontal-tb"), "Wrong writing mode")
    require(not scene["warnings"] and scene["cacheBytes"] and scene["previewCommands"], scene["warnings"])
    require(scene["resumes"] == len(pages) and scene["pageResumes"] == len(pages) - 1, "Skipped resume")
    require(len(pages) == 1 or scene["earlyPreview"], "Late preview")
    require(all(not p["forced"] and not p["blank"] and not p["footnotes"] for p in pages),
            "Clipping, blank or duplicate footnote")
    check_tracks(scene, count, GAP, fill, inset=inset)
    check_fragments(scene, inset)

    def track(item):
        page, column = slot(scene, item, inset)
        return page * count + column

    mapping = mapped(scene, source)
    selected, = [node for node, (_, raw) in mapping.items() if raw == quote.encode()]
    match = scene["selection"]
    # The exclusive endpoint can be the start of the following whitespace
    # node. In these chapters each selected paragraph ends before a newline.
    ends = [[selected, len(quote.encode())], [selected + 1, 0]]
    require(match["text"] == quote and match["start"] == [selected, 0] and
            match["end"] in ends, "Wrong UTF-8 selection")
    highlights = defaultdict(list)
    for box in scene["highlights"]:
        highlights[track(box)].append(box)
    groups = defaultdict(lambda: defaultdict(list))
    covered = set()
    for item in scene["text"]:
        if not item["node"] or not item["text"].strip():
            continue
        key, _ = mapping[item["node"]]
        index = track(item)
        groups[index][key if key in notes else "body"].append(item)
        if item["node"] == selected:
            x, y = item["x"] + item["width"] / 2, item["y"] + item["height"] / 2
            require(any(b["x"] <= x <= b["x"] + b["width"] and b["y"] <= y <= b["y"] + b["height"]
                        for b in highlights[index]), "Highlight missed selected text")
            covered.add(index)
    require(covered and set(highlights) == covered, "Unexpected highlight column")

    anchors = {a["id"]: a for a in scene["anchors"]}
    require(len(anchors) == len(scene["anchors"]), "Duplicate anchor")
    require(scene["footnotesInFlow"] == bool(notes), "Missing note promotion")
    targets = set(notes) | set(notes.values())
    require({link["href"][1:] for link in scene["links"]} == targets, "Lost citation or return link")
    for link in scene["links"]:
        track(link)
        require(link["footnote"] == (link["href"][1:] in notes), "Wrong link role")
    spans = {}
    for key, ref in notes.items():
        positions = sorted(i for i, group in groups.items() if key in group)
        require(positions and positions == list(range(positions[0], positions[-1] + 1)), f"Interrupted #{key}")
        require(track(anchors[key]) == track(anchors[ref]) == positions[0], f"Detached #{key}")
        require(anchors[key]["footnote"] and anchors[key]["footnoteText"], f"Missing preview for #{key}")
        spans[key] = [divmod(i, count) for i in positions]
    for group in groups.values():
        foot = [t for key in notes for t in group.get(key, [])]
        if foot and group.get("body"):
            require(max(t["y"] + t["height"] for t in group["body"]) <= min(t["y"] for t in foot) + .02,
                    "Body overlaps a note in the same column")
    return dict(pages=len(pages), pageResumes=scene["pageResumes"], occupied=len(scene["columnFragments"]),
                columns=scene["columns"], selectionSlots=[divmod(i, count) for i in sorted(covered)], notes=spans)


def run(exe, work):
    digest = sha256(exe.read_bytes()).hexdigest()
    runs, sources, selections = [], {}, {}
    for book, spine, path, inset, target, notes in books(work):
        sources[book.name] = sha256(book.read_bytes()).hexdigest()
        chapter, source = path.stem, path.read_bytes()
        vertical = book.name == STATION.name
        quote = ET.fromstring(source).find(f".//{{*}}p[@id='{target}']").text
        saved = work / (chapter + ".quote")
        for inline, block, count in PROFILES:
            w, h = (block, inline) if vertical else (inline, block)
            for mode in ("greedy", "optimized"):
                for fill in ("auto", "balance", "balance-all"):
                    case = f"{chapter}/{w}x{h}/{count}/{mode}/{fill}"
                    query = ("--load-quote", saved) if saved.exists() else ("--highlight", quote, "--save-quote", saved)
                    try:
                        scene = render(exe, book, spine, w, h, "--paragraph", mode, "--columns", str(count),
                                       "--column-gap", str(GAP), "--column-fill", fill, "--resume", "--cache-replay",
                                       "--preview", work / "preview.png", *query)
                        require(scene["paragraphStrategy"] == mode, "Wrong strategy")
                        info = inspect(scene, source, inset, notes, quote, vertical, count, fill)
                        require(selections.setdefault(chapter, scene["selection"]) == scene["selection"],
                                "A saved quote changed coordinates")
                    except Exception as error:
                        raise AssertionError(case) from error
                    runs.append(dict(case=case, book=book.name, spine=spine, **info))
        require(any(len(r["selectionSlots"]) > 1 for r in runs if r["case"].startswith(chapter + "/")),
                f"No selection crossed columns in {chapter}")
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Renderer changed during measurement")
    spans = [span for r in runs for span in r["notes"].values()]
    return dict(rendererSHA256=digest, sources=sources, selections=selections, cases=len(runs),
                pages=sum(r["pages"] for r in runs), pageResumes=sum(r["pageResumes"] for r in runs),
                occupied=sum(r["occupied"] for r in runs), crossColumns=sum(len(r["selectionSlots"]) > 1 for r in runs),
                crossPages=sum(len({i for i, _ in r["selectionSlots"]}) > 1 for r in runs),
                notes=len(spans), continuedNotes=sum(len(span) > 1 for span in spans), runs=runs)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="Retain the measurement report")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        result = run(args.exe.resolve(), Path(tmp))
    print({key: value for key, value in result.items() if key not in {"runs", "sources", "selections"}})
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
