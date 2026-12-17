"""Exercise tabular Flow pagination, source mapping and copy across viewports."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from publication import CHAPTERS, FONT, NAME, build
from geometry import EPS, Layout, bottom, require


SIZES = ((480, 560), (360, 420), (720, 640))
MODES = ("greedy", "optimized")
FIELDS = ("images", "anchors", "text", "pages", "sceneWidth", "sceneHeight", "warnings")


def render(exe, path, key, size, mode, png, report, *args):
    options = (["--spine", str(list(CHAPTERS).index(key) + 1)]
               if path.suffix == ".epub" else ["--font", FONT])
    cmd = [exe, path, "--paragraph", mode, "--width", str(size[0]), "--height", str(size[1]),
           "--json", report, "--output", png, *options, *args]
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    require(result.returncode == 0, f"{key}/{mode} {size} {result.stderr}")
    require(png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), "PNG was not written")
    scene = json.loads(report.read_bytes())
    require(scene["layoutEngine"] == "flow" and scene["paragraphStrategy"] == mode,
            "Wrong paragraph strategy")
    if "--resume" in args:
        n = len(scene["pages"])
        require(scene["resumes"] == n and scene["flowResumes"] == n - 1,
                f"Expected {n - 1} Flow checkpoint restores and {n} pagination restores")
    if "--cache-replay" in args:
        require(scene["cacheBytes"] > 0, "Cache replay skipped")
    if path.suffix == ".epub":
        require(scene["chapter"] == f"EPUB/{key}.xhtml", "Incorrect spine item")
        faces = {run["face"] for t in scene["text"] for run in t["runs"]}
        require(faces == {"book:EPUB/" + FONT.name}, f"Embedded font fallback {faces}")
    return scene


def compare(previous, current, label):
    for field in FIELDS:
        require(previous[field] == current[field], f"{label} changed {field}")


def verify(exe, book, key, size, mode, directory, work, save_pages):
    directory.mkdir(parents=True, exist_ok=True)
    report = work / "scene.json"

    def page(number, *args, stem="page", output=report):
        png = directory / f"{stem}-{number}.png"
        scene = render(exe, book, key, size, mode, png, output, "--page", str(number), *args)
        require(scene["page"] == number, "Incorrect page selected")
        fragment, = scene["fragments"]
        expected = scene["pages"][number - 1]
        require(abs(fragment["source"]["y"] - expected["top"]) < EPS and
                abs(bottom(fragment["source"]) - expected["bottom"]) < EPS, "Page source mismatch")
        return scene

    preview = directory / "preview.png"
    scene = page(1, "--resume", "--preview", preview, "--cache-replay", output=directory / "layout.json")
    layout = Layout(key, scene)
    summary = layout.check()
    require(scene["earlyPreview"] and scene["previewCommands"] and scene["flowCheckpointBytes"],
            "First page was not published early")
    require(preview.read_bytes() == (directory / "page-1.png").read_bytes(),
            "First preview changed after completing the same scene")
    cold = render(exe, book, key, size, mode, work / "cold.png", report)
    compare(cold, scene, "Cache replay or preview")

    # The full raw table selection includes original line breaks between
    # rows. None of the generated headers may contribute text or highlights.
    quote = work / (key + ".quote")
    capture = size == SIZES[0] and mode == MODES[0]
    flags = ("--highlight", layout.quote, "--save-quote", quote) if capture else ("--load-quote", quote)
    selected = page(1, *flags, "--cache-replay", "--resume", stem="copy", output=directory / "selection.json")
    compare(scene, selected, "Resolving a quote")
    layout.check_selection(selected)
    ranges = selected["selection"]
    for number in range(2, len(layout.pages) + 1):
        if not save_pages and number != len(layout.pages):
            continue
        compare(scene, page(number), f"Page {number}")
        marked = page(number, "--load-quote", quote, stem="copy")
        require(marked["selection"] == ranges and marked["highlights"] == selected["highlights"],
                "Turning the page relocated the selection")
    if size == SIZES[0]:
        standalone = render(exe, CHAPTERS[key], key, size, mode, work / "standalone.png", report,
                            "--load-quote", quote, "--cache-replay", "--resume")
        native = Layout(key, standalone)
        native.check()
        native.check_selection(standalone)
        require(standalone["selection"] == ranges, "EPUB packaging changed source anchors")
    return summary, ranges


def probe_rowspan(exe, book, mode, out, work, selection):
    """Place a page edge between the two readings taken at 05:30."""
    size = (480, 448)
    directory = out / "rowspan" / mode
    directory.mkdir(parents=True, exist_ok=True)
    scene = render(exe, book, "watch", size, mode, directory / "start.png", directory / "layout.json",
                   "--load-quote", work / "watch.quote", "--resume", "--cache-replay")
    layout = Layout("watch", scene)
    summary = layout.check()
    layout.check_selection(scene)
    require(scene["selection"] == selection, "A split rowspan changed the source selection")
    rows = [layout.page(layout.anchors[key]) for key in ("twice", "inner")]
    require(rows[1] == rows[0] + 1, "The short viewport did not exercise a split rowspan")
    require(layout.page(layout.anchors["four"]) == summary["longRowPages"][0],
            "The oversized entry did not use the open space after the 06:00 reading")
    for number in rows:
        step = render(exe, book, "watch", size, mode, directory / f"page-{number}.png", work / "scene.json",
                      "--page", str(number))
        compare(scene, step, "Spanned page turn")
    return dict(summary, viewport=size, rowPages=rows)


def check(exe, out, work, cases, keep):
    book = out / "books" / NAME
    book.parent.mkdir(parents=True, exist_ok=True)
    data = build()
    require(build() == data, "EPUB bytes changed across builds")
    book.write_bytes(data)
    report = {"bookSHA256": sha256(data).hexdigest(), "rendererSHA256": sha256(exe.read_bytes()).hexdigest(),
              "chapters": {}}
    for key in cases:
        chapter = report["chapters"][key] = {"layouts": {}}
        for size in SIZES:
            profile = f"{size[0]}x{size[1]}"
            for mode in MODES:
                relative = f"{key}/{profile}/{mode}"
                try:
                    summary, selection = verify(exe, book, key, size, mode, out / relative, work, keep)
                except Exception as e:
                    raise AssertionError(f"{relative} failed, {e}") from e
                require(chapter.setdefault("selection", selection) == selection,
                        "Strategy or viewport change lost source selection")
                chapter["layouts"].setdefault(profile, {})[mode] = summary
                print(relative, summary)
        if key == "watch":
            chapter["rowspanProbe"] = {}
            for mode in MODES:
                probe = probe_rowspan(exe, book, mode, out, work, chapter["selection"])
                chapter["rowspanProbe"][mode] = probe
                print(f"rowspan/{mode}", probe)
    (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if keep:
        from gallery import generate
        generate(out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--case", choices=CHAPTERS, action="append", dest="cases")
    parser.add_argument("--out", type=Path, help="Keep EPUB, HTML gallery, reports, previews and every PNG")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        check(args.exe.resolve(), args.out or work, work, args.cases or CHAPTERS, bool(args.out))
