"""Check whether visible section headings stay with the first line of their own prose."""

import argparse
from collections import defaultdict
from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
from fixtures import coast, fixtures

require = coast.require
MODES = ("greedy", "optimized")
SIZES = coast.SIZES + ((390, 844),)
# Scale the available height, as when a toolbar or split window takes space.
DEVICES = ((375, 667), (430, 932), (667, 375), (844, 390), (820, 1180), (1180, 820))
EXTRA = tuple(dict.fromkeys((w, max(320, round(h * fraction))) for w, h in DEVICES
                            for fraction in (1, .86, .72)))
SAMPLES = {"south-left": ((568, 320), "second"), "north-right": ((320, 480), "first"),
           "english": ((390, 844), "part-return"), "vertical": ((360, 520), "part-selection")}
EPS = .02


def bottom(box):
    return box["y"] + box["height"]


def right(box):
    return box["x"] + box["width"]


def overlaps(a, b):
    return (min(right(a), right(b)) > max(a["x"], b["x"]) + EPS and
            min(bottom(a), bottom(b)) > max(a["y"], b["y"]) + EPS)


def bounds(items, page):
    x = min(t["x"] for t in items)
    y = min(t["y"] for t in items)
    return [x, y - page["top"], max(map(right, items)) - x, max(map(bottom, items)) - y]


def inspect(scene, fixture):
    """Use UTF-8 source nodes to identify each real heading and opening line."""
    vertical = fixture.name == "vertical"
    expected = "vertical-rl" if vertical else "horizontal-tb"
    require(scene["writingMode"] == expected and scene["layoutEngine"] == "flow", "Wrong writing mode")
    require(not scene["missingGlyphs"] and not scene["warnings"], f"Missing glyphs or warnings {scene['warnings']}")
    w, h, pages = scene["width"], scene["height"], scene["pages"]
    require(scene["flowResumes"] == len(pages) - 1 and scene["resumes"] == len(pages),
            "Incomplete checkpoint replay")
    require(scene["cacheBytes"] and scene["previewCommands"] and
            (len(pages) == 1 or scene["earlyPreview"]), "Skipped cache or preview")
    require(all(not p["blank"] and not p["forced"] for p in pages), "Blank page or clipped line")
    require(scene["selection"]["text"] == fixture.query and scene["highlights"], "Lost selected text")
    mapping = coast.mapped(scene, fixture.source)
    words = defaultdict(list)
    anchors = {item["id"]: item for item in scene["anchors"]}
    require(len(anchors) == len(scene["anchors"]), "Duplicate anchor")

    def page(item):
        sheet = int((item["y"] + EPS) // h)
        require(0 <= sheet < len(pages) and pages[sheet]["top"] <= item["y"] + EPS and
                bottom(item) <= pages[sheet]["bottom"] + EPS, "Box crosses a page")
        return sheet + 1

    for item in scene["text"]:
        if not item["node"] or not item["text"].strip():
            continue
        page(item)
        require(item["x"] >= -EPS and right(item) <= w + EPS, f"Text overflow near {item['text']}")
        words[mapping[item["node"]][0]].append(item)

    pairs = []
    for heading, paragraph, title in fixture.pairs():
        label = words[heading]
        first = min(words[paragraph], key=lambda item: (item["node"], item["begin"]))
        # Use only real first-line words in the opening paragraph. A
        # following figure, caption or carried note cannot satisfy this test.
        if vertical:
            start_x = first["x"] + first["width"] / 2
            line = [t for t in words[paragraph] if page(t) == page(first) and
                    abs(t["x"] + t["width"] / 2 - start_x) < EPS]
        else:
            line = [t for t in words[paragraph] if abs(t["baseline"] - first["baseline"]) < EPS]
        require(label and line and first["begin"] == 0, f"Missing heading or opening text #{heading}")
        title_page, body_page = page(label[0]), page(first)
        require(all(page(t) == title_page for t in label), f"Short heading #{heading} was split")
        require(page(anchors[heading]) == title_page and overlaps(anchors[heading], label[0]) and
                page(anchors[paragraph]) == body_page and overlaps(anchors[paragraph], first),
                f"Incorrect anchor for #{heading} or #{paragraph}")
        require(title_page <= body_page, f"Heading #{heading} follows its own paragraph")
        if title_page == body_page:
            require(not any(overlaps(a, b) for a in label for b in line), f"Heading #{heading} overlaps prose")
            if vertical:
                require(right(first) <= min(item["x"] for item in label) + EPS, "Expected the next column on the left")
            else:
                require(first["y"] >= max(map(bottom, label)) - EPS, "Expected the first line below the title")
        pairs.append({"heading": heading, "title": title, "paragraph": paragraph,
                      "headingPage": title_page, "bodyPage": body_page,
                      "firstAnchor": [first["node"], first["begin"]],
                      "titleBox": bounds(label, pages[title_page - 1]),
                      "lineBox": bounds(line, pages[body_page - 1])})
    stats = {"pages": len(pages), "flowResumes": scene["flowResumes"], "pairs": pairs,
             "detached": sum(p["headingPage"] != p["bodyPage"] for p in pairs)}
    if fixture.position:
        # Run the original suite's note, float, margin and back-link assertions.
        facts = coast.check(scene, fixture.source, fixture.position, fixture.side, h)
        stats.update(figurePage=facts["figure"], notePages=facts["notePages"])
        if fixture.position == "south" and (w, h) == (568, 320):
            long = facts["notePages"]["long"]
            require(long[0] < facts["figure"] < long[-1] and facts["beside"],
                    "The continuation monopolized the sheet")
    elif fixture.name == "english":
        for index in (1, 2):
            note, ref = anchors[f"n{index}"], anchors[f"r{index}"]
            require(note["footnote"] and page(note) == page(ref), "The short note detached")
    return stats


def run_one(exe, fixture, size, mode, work, quote):
    flags = ("--load-quote", quote) if quote.exists() else ("--highlight", fixture.query, "--save-quote", quote)
    scene = coast.render(exe, fixture.path, 1, *size, *fixture.arguments(mode),
                         "--cache-replay", "--resume", "--preview", work / "preview.png", *flags)
    require(scene["paragraphStrategy"] == mode, "Wrong paragraph strategy")
    return scene, inspect(scene, fixture)


def capture(exe, fixture, size, mode, stats, scene, directory, tag):
    """Paint the real heading page, the opening page and immediate context."""
    target = SAMPLES[fixture.name][1]
    pair, = [item for item in stats["pairs"] if item["heading"] == target]
    low = max(1, pair["headingPage"] - 1)
    high = min(stats["pages"], pair["bodyPage"] + 1)
    stem = f"{fixture.name}/{mode}/{tag}"
    (directory / stem).mkdir(exist_ok=True, parents=True)
    for number in range(low, high + 1):
        page = coast.render(exe, fixture.path, 1, *size, *fixture.arguments(mode), "--page", str(number))
        require(page["page"] == number and all(scene[k] == page[k] for k in
                ("pages", "text", "images", "anchors", "links")), "Page turn changed the final scene")
        (directory / stem / f"{number}.png").write_bytes((fixture.path.parent / "report.png").read_bytes())
    return dict(pair, pages=stats["pages"], low=low, high=high, stem=stem,
                figurePage=stats.get("figurePage"), longNote=stats.get("notePages", {}).get("long"))


def measure(exe, work, extended, directory=None, tag="current"):
    digest = sha256(exe.read_bytes()).hexdigest()
    runs, samples, hashes, selections = [], {}, {}, {}
    for fixture in fixtures(work):
        hashes[fixture.name] = sha256(fixture.path.read_bytes()).hexdigest()
        quote = work / (fixture.name + ".quote")
        saved = None
        sizes = SIZES + (EXTRA if extended and fixture.name in SAMPLES else ())
        for size in sizes:
            for mode in MODES:
                label = f"{fixture.name}/{size[0]}x{size[1]}/{mode}"
                try:
                    scene, stats = run_one(exe, fixture, size, mode, work, quote)
                    if saved is None:
                        saved = scene["selection"]
                        selections[fixture.name] = saved
                    require(saved == scene["selection"], "Selection changed across reflow or strategy")
                    if directory and fixture.name in SAMPLES and size == SAMPLES[fixture.name][0]:
                        (directory / "sources").mkdir(parents=True, exist_ok=True)
                        (directory / "sources" / fixture.path.name).write_bytes(fixture.path.read_bytes())
                        sample = samples.setdefault(fixture.name, {"size": size, "source": fixture.path.name})
                        sample[mode] = capture(exe, fixture, size, mode, stats, scene, directory, tag)
                except Exception as exc:
                    raise AssertionError(f"{label} failed, {exc}") from exc
                for pair in stats["pairs"]:
                    del pair["titleBox"], pair["lineBox"]
                runs.append(dict(case=label, **stats))
    require(sha256(exe.read_bytes()).hexdigest() == digest, "Renderer changed while measuring")
    return {"rendererSHA256": digest, "sources": hashes, "selections": selections, "cases": len(runs),
            "pages": sum(row["pages"] for row in runs), "flowResumes": sum(row["flowResumes"] for row in runs),
            "headings": sum(len(row["pairs"]) for row in runs), "detached": sum(row["detached"] for row in runs),
            "runs": runs}, samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--extended", action="store_true", help="Sweep additional device heights")
    parser.add_argument("--before", type=Path, help="Older reference renderer for side-by-side comparison")
    parser.add_argument("--out", type=Path, help="Save a JSON report and an offline gallery in this directory")
    args = parser.parse_args()
    samples, reports = {}, {}
    with tempfile.TemporaryDirectory() as temp:
        for tag, exe in (("before", args.before), ("current", args.exe)):
            if not exe:
                continue
            report, sheets = measure(exe.resolve(), Path(temp), args.extended, args.out, tag)
            print(tag, {k: report[k] for k in ("cases", "pages", "flowResumes", "headings", "detached")})
            reports[tag] = report
            samples[tag] = sheets
    if args.before:
        require(reports["before"]["sources"] == reports["current"]["sources"], "Different comparison sources")
        require(reports["before"]["selections"] == reports["current"]["selections"], "Saved quote changed source")
        require(reports["before"]["cases"] == reports["current"]["cases"], "Mismatched comparison matrix")
        for old, new in zip(reports["before"]["runs"], reports["current"]["runs"]):
            require(old["case"] == new["case"] and
                    [p["firstAnchor"] for p in old["pairs"]] == [p["firstAnchor"] for p in new["pairs"]],
                    "Opening paragraph changed DOM coordinates")
    if args.out:
        (args.out / "report.json").write_text(json.dumps(reports, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    failures = [r["case"] for r in reports["current"]["runs"] if r["detached"]]
    require(not failures, f"Heading detached from real prose in {len(failures)} cases including {failures[:5]}")
    if args.out:
        template = Path(__file__).with_name("gallery.html").read_text(encoding="utf-8")
        payload = json.dumps(samples, ensure_ascii=False).replace("<", "\\u003c")
        (args.out / "index.html").write_text(template.replace("/*SAMPLES*/", payload), encoding="utf-8")


if __name__ == "__main__":
    main()
