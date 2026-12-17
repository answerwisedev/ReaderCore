"""Verify the illustrated horizontal Flow scenes, source ranges and rendered pages offline."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from xml.etree import ElementTree as ET

sys.dont_write_bytecode = True
from publication import ROOT, CHAPTERS, FONT, NAME, build, source
from geometry import EPS, Layout, bottom, intersects, require
from gallery import generate
sys.path.insert(0, str(ROOT.parents[1] / "examples/render"))
from test_paint import read_png


SCENE_FIELDS = ("text", "images", "anchors", "pages", "sceneWidth", "sceneHeight", "warnings")
STRATEGIES = ("greedy", "optimized")


def run(exe, book, key, mode, size, stem, *args):
    report = stem.with_suffix(".json")
    png = stem.with_suffix(".png")
    options = ["--spine", str(CHAPTERS.index(key) + 1)] if book.suffix == ".epub" else ["--font", FONT]
    command = [exe, book, "--paragraph", mode, "--width", str(size[0]), "--height", str(size[1]),
               "--json", report, "--output", png, *options, *args]
    result = subprocess.run(command, text=True, capture_output=True, timeout=30)
    require(result.returncode == 0, f"{key}/{mode} {result.stderr}")
    scene = json.loads(report.read_bytes())
    require(scene["layoutEngine"] == "flow" and scene["paragraphStrategy"] == mode, "Unexpected layout engine")
    if "--resume" in args and "--continuous" not in args:
        require(scene["flowResumes"] == len(scene["pages"]) - 1,
                f"{key}/{mode} did not restore Flow at every non-final page boundary")
    require(png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), "No PNG output")
    if book.suffix == ".epub":
        require(scene["chapter"] == "EPUB/" + key + ".xhtml", "Incorrect spine item")
        faces = {r["face"] for c in scene["text"] for r in c["runs"]}
        require(faces == {"book:EPUB/fonts/" + FONT.name}, f"Embedded font missing {faces}")
    return scene


def equal_scene(first, second, context):
    for field in SCENE_FIELDS:
        require(first[field] == second[field], f"{context} changed {field}")


def paint_page(layout, scene, path, index):
    """Locate the actual paint through the compositor's source and destination rectangles."""
    require(scene["page"] == index + 1, "Wrong page selected")
    frag, = scene["fragments"]
    origin, dest = frag["source"], frag["destination"]
    page = layout.pages[index]
    require(abs(page["top"] - origin["y"]) < EPS and abs(page["bottom"] - bottom(origin)) < EPS,
            "The composed page does not match source progress")
    images = [im for im in layout.images if layout.page(im) == index]
    if not images:
        return
    pixel = read_png(path)
    for im in images:
        left = im["x"] + dest["x"] - origin["x"]
        top = im["y"] + dest["y"] - origin["y"]
        # Sample the interior only. A flat background should not pass as an SVG.
        colors = {pixel(left + x * im["width"] / 21, top + y * im["height"] / 21)
                  for x in range(1, 21) for y in range(1, 21)}
        require(len(colors) > 1, f"Unpainted {im['src']} on page {index + 1}")


def passage():
    raw = ET.parse(source("logbook")).findtext(".//{*}p[@id='survey']")
    return raw[raw.index("Before we reached"):raw.index(" I took the smaller")]


def selection(layout, scene):
    query = passage()
    node, = [n for n, (key, raw) in layout.mapping.items() if key == "survey"]
    raw = layout.mapping[node][1]
    start = raw.index(query.encode())
    end = start + len(query.encode())
    want = {"text": query, "start": [node, start], "end": [node, end]}
    require(scene["selection"] == want, "Cross-page selection changed original text or UTF-8 endpoints")
    selected = [c for c in layout.blocks["survey"] if c["end"] > start and c["begin"] < end]
    highlight = scene["highlights"]
    pages = {layout.page(c) for c in selected}
    require(len(pages) > 1 and pages == {layout.page(box) for box in highlight}, "Missing selection page")
    for c in selected:
        require(any(intersects(box, c) for box in highlight), f"Highlight misses {c['text']}")
    for box in highlight:
        require(not intersects(box, layout.anchors["pool"]), "Selection intersects the figure")
    for c in layout.logical:
        if c["node"] != node or c["end"] <= start or c["begin"] >= end:
            require(not any(intersects(box, c) for box in highlight),
                    f"Selection included unrelated text {c['text']!r}")
    return sorted(n + 1 for n in pages)


def check_copy(exe, book, mode, layout, directory, work):
    # Copy from the original DOM, including the caption before the survey.
    # Geometry may display the start of that paragraph on an earlier page.
    text = "".join(layout.body.itertext()).strip()
    quote = work / "chapter.quote"
    flags = ("--highlight", text, "--save-quote", quote) if mode == "greedy" else ("--load-quote", quote)
    scene = run(exe, book, "logbook", mode, (480, 560), work / "chapter", "--cache-replay", *flags)
    equal_scene(layout.scene, scene, "Copying the chapter")
    require(scene["selection"]["text"] == text, "Copy changed the source order of the caption and prose")
    require(all(any(intersects(word, box) for box in scene["highlights"]) for word in layout.logical),
            "Chapter selection omitted an original word")
    for size, options in (((390, 660), ()), ((480, 560), ("--continuous",))):
        moved = run(exe, book, "logbook", mode, size, work / "moved", "--load-quote", quote, *options)
        require(moved["selection"] == scene["selection"], "Reflow changed the chapter copy order")
    caption = layout.blocks["pool"]
    raw = "".join(layout.figures["pool"].itertext()).strip()
    caption_page = layout.page(caption[0]) + 1
    selected = run(exe, book, "logbook", mode, (480, 560), directory / "caption",
                   "--page", str(caption_page), "--highlight", raw, "--cache-replay", "--resume")
    equal_scene(layout.scene, selected, "Highlighting the caption")
    value = selected["selection"]
    require(value["text"] == raw and value["start"] == [caption[0]["node"], caption[0]["begin"]] and
            value["end"] in ([caption[-1]["node"], caption[-1]["end"]], [caption[-1]["node"] + 1, 0]),
            "Caption selection lost its DOM endpoints")
    for word in layout.logical:
        marked = any(intersects(word, box) for box in selected["highlights"])
        require(marked == (layout.mapping[word["node"]][0] == "pool"), "Caption selection crossed into prose")
    return len(text.encode())


def check_baseline(exe, book, mode, current, directory):
    scene = run(exe, book, "logbook", mode, (480, 560), directory / "before",
                "--resume", "--cache-replay")
    old = Layout("logbook", scene)
    old.check_content()
    old.caption("pool", "caption", old.images[0])
    require(old.mapping == current.mapping, "Baseline source coordinates differ")
    require(old.page(old.anchors["pool"]) == current.page(current.anchors["pool"]) and
            old.page(old.anchors["survey"]) == old.page(old.anchors["pool"]),
            "Expected a baseline renderer that moves the paragraph with the figure")
    lead, _, _ = old.survey_lines()
    return {"pages": len(old.pages), "leadLines": len(lead)}


def check_logbook(exe, book, mode, layout, directory, work, before):
    # The same selector is resolved across modes, viewports and the continuous
    # chapter. Its endpoints remain source coordinates rather than paint offsets.
    quote = work / "survey.quote"
    flags = ("--highlight", passage(), "--save-quote", quote) if mode == "greedy" else ("--load-quote", quote)
    scene = run(exe, book, "logbook", mode, (480, 560), directory / "selection-2",
                "--page", "2", "--cache-replay", "--resume", *flags)
    equal_scene(layout.scene, scene, "Selecting text")
    visible_pages = selection(layout, scene)
    require(visible_pages[:2] == [1, 2], "Selection must cover the lead and the wrapped continuation")
    for number in visible_pages:
        if number != scene["page"]:
            page = run(exe, book, "logbook", mode, (480, 560), directory / f"selection-{number}",
                       "--page", str(number), "--load-quote", quote)
            require(page["selection"] == scene["selection"] and page["highlights"] == scene["highlights"],
                    "Quote changed after turning a page")
    continuous = run(exe, book, "logbook", mode, (480, 560), directory / "continuous",
                     "--continuous", "--load-quote", quote, "--cache-replay")
    require(continuous["selection"] == scene["selection"], "Continuous reading changed the selection")
    unpaged = Layout("logbook", continuous)
    first = unpaged.images[0]
    caption = unpaged.blocks["pool"]
    # Use the continuous layout to include the actual line height and
    # paragraph margins, which do not belong to the last text command.
    limit = layout.scene["height"] - layout.vertical
    require(bottom(first) <= limit < bottom(unpaged.anchors["pool"]) and
            bottom(first) < min(c["y"] for c in caption), "Image fits alone but its caption must move")
    resized = run(exe, book, "logbook", mode, (390, 660), directory / "reflow",
                  "--load-quote", quote, "--cache-replay", "--resume")
    narrow = Layout("logbook", resized)
    narrow.check_content()
    narrow.caption("pool", "caption", narrow.images[0])
    narrow.wrap("survey", narrow.anchors["pool"], "left", 18)
    narrow.check_later_margin()
    selection(narrow, resized)
    require(resized["selection"] == scene["selection"] and resized["highlights"] != scene["highlights"],
            "Viewport change lost the quote or did not reflow the highlight")
    raw = run(exe, source("logbook"), "logbook", mode, (480, 560), directory / "standalone",
              "--highlight", passage(), "--resume")
    selection(Layout("logbook", raw), raw)
    require(raw["selection"] == scene["selection"], "Packaging changed the selected DOM range")
    lead, beside, after = layout.survey_lines()
    details = {"selectionPages": visible_pages, "leadLines": len(lead), "wrappedLines": len(beside),
               "restoredLines": len(after), "chapterBytes": check_copy(exe, book, mode, layout, directory, work)}
    if before:
        details["before"] = check_baseline(before, book, mode, layout, directory)
    return details


def check_profiles(exe, book, key, mode, work):
    profiles = {}
    for name, size in (("narrow", (390, 844)), ("large", (720, 960))):
        preview = work / "alternate-preview.png"
        css = source(key).parent / (name + ".css")
        scene = run(exe, book, key, mode, size, work / "alternate", "--styles", css,
                    "--preview", preview, "--resume", "--cache-replay")
        layout = Layout(key, scene, narrow=name == "narrow")
        layout.check_layout()
        require(preview.read_bytes() == (work / "alternate.png").read_bytes(), f"{name} preview changed")
        require(scene["cacheBytes"] and scene["resumes"] == len(layout.pages), f"{name} replay skipped")
        profiles[name] = len(layout.pages)
    return profiles


def check_case(exe, book, key, mode, out, work, before):
    directory = out / mode / key
    directory.mkdir(parents=True, exist_ok=True)
    size = (480, 560) if key == "logbook" else (720, 960)
    preview = directory / "preview.png"
    page = directory / "page-1"
    scene = run(exe, book, key, mode, size, page, "--preview", preview, "--resume", "--cache-replay")
    layout = Layout(key, scene)
    layout.check_layout()
    count = len(layout.pages)
    require(scene["resumes"] == count and scene["cacheBytes"] > 0, "Checkpoint or cache replay skipped")
    if count > 1:
        require(scene.get("flowCheckpointBytes", 0) > 0 and scene["earlyPreview"], "Missing early Flow preview")
    cold = run(exe, book, key, mode, size, work / "cold")
    equal_scene(scene, cold, "Preview or cache replay")
    require(preview.read_bytes() == page.with_suffix(".png").read_bytes() == (work / "cold.png").read_bytes(),
            f"{key} preview differs from final first page")
    for index in range(count):
        target = directory / f"page-{index + 1}"
        current = scene if not index else run(exe, book, key, mode, size, target, "--page", str(index + 1))
        equal_scene(scene, current, f"Page {index + 1}")
        paint_page(layout, current, target.with_suffix(".png"), index)
    details = {"pages": count, "flowResumes": scene["flowResumes"], "images": len(layout.images),
               "imagePages": [layout.page(i) + 1 for i in layout.images],
               "anchors": {k: layout.page(a) + 1 for k, a in layout.anchors.items()}}
    if key == "logbook":
        details.update(check_logbook(exe, book, mode, layout, directory, work, before))
    else:
        details["alternatePageCounts"] = check_profiles(exe, book, key, mode, work)
    print(mode, key, details)
    return details


def check(exe, cases, out, work, before=None):
    out.mkdir(parents=True, exist_ok=True)
    target = out / "books" / NAME
    target.parent.mkdir(exist_ok=True)
    data = build()
    require(data == build(), "Unstable EPUB bytes")
    target.write_bytes(data)
    result = {"bookSHA256": sha256(data).hexdigest(), "rendererSHA256": sha256(exe.read_bytes()).hexdigest()}
    if before:
        result["beforeSHA256"] = sha256(before.read_bytes()).hexdigest()
    for mode in STRATEGIES:
        result[mode] = {}
        for key in cases:
            try:
                result[mode][key] = check_case(exe, target, key, mode, out, work, before)
            except Exception as e:
                raise AssertionError(f"{key}/{mode}: {e}") from e
    require(result["rendererSHA256"] == sha256(exe.read_bytes()).hexdigest(), "Changed renderer during test")
    (out / "report.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--case", dest="cases", action="append", choices=CHAPTERS)
    parser.add_argument("--before", type=Path, help="Optional pre-deferral renderer for a page-one comparison")
    parser.add_argument("--out", type=Path, help="Keep EPUB, previews, page images and JSON reports")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        check(args.exe.resolve(), args.cases or CHAPTERS, args.out or work, work,
              args.before.resolve() if args.before else None)
        if args.out:
            generate(args.out)
