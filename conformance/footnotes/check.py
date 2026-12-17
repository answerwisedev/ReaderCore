"""Verify Flow footnotes, page turns, source selection and the continuous counterpart."""

import argparse
from hashlib import sha256
import json
from math import ceil
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from publication import CHAPTERS, FONT, NAME, build
from geometry import EPS, Layout, bottom, original, require


SIZES = ((480, 560), (360, 420), (720, 640))
MODES = ("greedy", "optimized")
FIELDS = ("anchors", "links", "text", "sceneWidth", "footnotesInFlow", "warnings")


def render(exe, path, key, size, mode, png, report, *extra):
    options = (["--spine", str(list(CHAPTERS).index(key) + 1)]
               if path.suffix == ".epub" else ["--font", FONT])
    cmd = [exe, path, "--paragraph", mode, "--width", str(size[0]), "--height", str(size[1]),
           "--json", report, "--output", png, *options, *extra]
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    require(result.returncode == 0, f"{key}/{mode} {size} {result.stderr}")
    require(png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), "PNG was not written")
    scene = json.loads(report.read_bytes())
    require(scene["layoutEngine"] == "flow" and scene["paragraphStrategy"] == mode and
            scene["writingMode"] == "horizontal-tb", "Wrong Flow configuration")
    if "--resume" in extra:
        count = len(scene["pages"])
        expected = 0 if "--continuous" in extra else count - 1
        require(scene["resumes"] == count and scene["flowResumes"] == expected,
                f"Expected {expected} flow checkpoint restores and {count} pagination restores")
    if "--cache-replay" in extra:
        require(scene["cacheBytes"] > 0, "Cache replay skipped")
    if path.suffix == ".epub":
        require(scene["chapter"] == f"EPUB/{key}.xhtml", "Incorrect spine item")
        faces = {run["face"] for t in scene["text"] for run in t["runs"]}
        require(faces == {"book:EPUB/" + FONT.name}, f"Embedded font fallback {faces}")
    return scene


def compare(a, b, label, resized=False):
    fields = FIELDS if resized else FIELDS + ("pages", "sceneHeight")
    for key in fields:
        require(a[key] == b[key], f"{label} changed {key}")


def verify(exe, book, key, size, mode, directory, work, keep):
    directory.mkdir(parents=True, exist_ok=True)
    json_file = work / "scene.json"
    quote = work / (key + ".quote")
    preview = directory / "preview.png"

    def page(number, *flags, prefix="page", report=json_file):
        png = directory / f"{prefix}-{number}.png"
        scene = render(exe, book, key, size, mode, png, report, "--page", str(number), *flags)
        require(scene["page"] == number, "Incorrect page selected")
        fragment, = scene["fragments"]
        expected = scene["pages"][number - 1]
        require(abs(fragment["source"]["y"] - expected["top"]) < EPS and
                abs(bottom(fragment["source"]) - expected["bottom"]) < EPS, "Page source mismatch")
        return scene

    scene = page(1, "--resume", "--preview", preview, "--cache-replay", report=directory / "layout.json")
    layout = Layout(key, scene)
    summary = layout.check()
    if len(layout.pages) > 1:
        require(scene["earlyPreview"] and scene["flowCheckpointBytes"], "Missing early first page")
    require(scene["previewCommands"] and preview.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"),
            "Preview was not painted")
    cold = render(exe, book, key, size, mode, work / "cold.png", json_file)
    compare(cold, scene, "Preview or cache replay")

    capture = size == SIZES[0] and mode == MODES[0]
    all_text = work / (key + "-chapter.quote")
    flags = ("--highlight", original(layout.body), "--save-quote", all_text) if capture else ("--load-quote", all_text)
    chapter = render(exe, book, key, size, mode, work / "all.png", json_file, *flags)
    chapter_copy = layout.whole_chapter(chapter)
    flags = ("--highlight", layout.quote, "--save-quote", quote) if capture else ("--load-quote", quote)
    selected = page(1, *flags, "--resume", "--cache-replay", prefix="copy", report=directory / "selection.json")
    compare(scene, selected, "Selecting a note")
    selection = layout.selection(selected)
    for number in range(2, len(layout.pages) + 1):
        if not keep and number != len(layout.pages):
            continue
        compare(scene, page(number), "Turning the page")
        marked = page(number, "--load-quote", quote, prefix="copy")
        require(marked["selection"] == selection and marked["highlights"] == selected["highlights"],
                "Turning the page relocated the selection")

    if size == SIZES[0]:
        standalone = render(exe, CHAPTERS[key], key, size, mode, work / "standalone.png", json_file,
                            "--load-quote", quote, "--cache-replay", "--resume")
        native = Layout(key, standalone)
        native.check()
        require(native.selection(standalone) == selection, "EPUB packaging changed source anchors")

    # Continuous Flow keeps every aside in DOM position. The CLI normally
    # draws only the first screen. Export one tall viewport for the gallery.
    stream = render(exe, book, key, size, mode, work / "first.png", directory / "continuous.json",
                    "--continuous", "--load-quote", quote, "--resume", "--cache-replay")
    scroll = Layout(key, stream, continuous=True)
    summary["continuous"] = scroll.check()
    require(scroll.selection(stream) == selection, "Scrolling changed the original note range")
    copied = render(exe, book, key, size, mode, work / "all.png", json_file, "--continuous", "--load-quote", all_text)
    require(scroll.whole_chapter(copied) == chapter_copy, "Continuous mode changed chapter copy")
    if keep:
        full = (size[0], ceil(stream["sceneHeight"]))
        for name, flags in (("page", ()), ("copy", ("--load-quote", quote))):
            tall = render(exe, book, key, full, mode, directory / f"scroll-{name}.png",
                          json_file, "--continuous", *flags)
            compare(stream, tall, "Taller continuous viewport", resized=True)
            if flags:
                require(tall["selection"] == selection and tall["highlights"] == stream["highlights"],
                        "Taller continuous viewport moved the selection")
        summary["continuous"]["height"] = full[1]
    notes = {name: layout.anchors[name]["footnoteText"] for name in layout.notes}
    return summary, {"selection": selection, "notes": notes, "chapterCopy": chapter_copy}


def check(exe, out, work, cases, keep):
    book = out / "books" / NAME
    book.parent.mkdir(parents=True, exist_ok=True)
    data = build()
    require(build() == data, "EPUB builds are not byte-identical")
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
                    info, source = verify(exe, book, key, size, mode, out / relative, work, keep)
                except Exception as exc:
                    raise AssertionError(f"{relative} failed, {exc}") from exc
                for field, value in source.items():
                    require(chapter.setdefault(field, value) == value,
                            f"{relative} changed the source field {field}")
                chapter["layouts"].setdefault(profile, {})[mode] = info
                print(relative, info["pages"], "pages", info["notePages"], info["flowResumes"], "restores")
    require(sha256(exe.read_bytes()).hexdigest() == report["rendererSHA256"], "Renderer changed during test")
    (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if keep:
        from gallery import generate
        generate(out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--case", choices=CHAPTERS, action="append", dest="cases")
    parser.add_argument("--out", type=Path, help="Keep the EPUB, gallery, reports, previews and page images")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        check(args.exe.resolve(), args.out or work, work, args.cases or CHAPTERS, bool(args.out))
